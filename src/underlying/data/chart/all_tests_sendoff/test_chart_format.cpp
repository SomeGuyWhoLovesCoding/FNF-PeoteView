#define _CRT_SECURE_NO_WARNINGS
#include "../formats/funkin-view-vibe/chart_format.h"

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
	n.pos = pos; n.dur = dur; n.idx = idx; n.setKind(type, lane);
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
static uint64_t elemAt(const std::vector<uint8_t>& payload, size_t i) {
	return fvc8::getU64(payload.data() + fvc8::kShardHeaderBytes + i * 8u);
}
static std::vector<uint8_t> buildShard(const std::vector<uint64_t>& elems, uint32_t noteCount,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange, uint32_t incrementCount,
		double firstPos, double lastPos) {
	std::vector<uint8_t> out;
	fvc8::putU32(out, (uint32_t)elems.size());
	fvc8::putU32(out, noteCount);
	fvc8::putU32(out, laneRange);
	fvc8::putU32(out, typeRange);
	fvc8::putU32(out, indexRange);
	fvc8::putU32(out, incrementCount);
	fvc8::putF64(out, firstPos);
	fvc8::putF64(out, lastPos);
	for (uint64_t e : elems) fvc8::putU64(out, e);
	return out;
}
struct MarkerTally { uint32_t lane = 0, type = 0, index = 0, notes = 0, holds = 0; };
static MarkerTally tallyMarkers(const std::vector<uint8_t>& payload) {
	fvc8::ShardStats st;
	MarkerTally t;
	if (!fvc8::parseShardHeader(payload.data(), payload.size(), st)) return t;
	if (st.elemCount < 2u * fvc8::kMarkerSlotElems) return t;
	if (elemAt(payload, 0) != fvc8::kNotePosMarker) return t;
	const uint32_t durStart = fvc8::partStartElem(st, fvc8::kDurationPart);
	if (durStart < fvc8::kMarkerSlotElems || durStart >= st.elemCount) return t;
	if (elemAt(payload, durStart) != fvc8::kNoteDurMarker) return t;
	for (uint32_t i = fvc8::kMarkerSlotElems; i < durStart; ) {
		const uint64_t b = elemAt(payload, i);
		if (b == fvc8::kLaneIncrementMarker) { ++t.lane; i += fvc8::kMarkerSlotElems; continue; }
		if (b == fvc8::kTypeIncrementMarker) { ++t.type; i += fvc8::kMarkerSlotElems; continue; }
		if (b == fvc8::kIndexIncrementMarker) { ++t.index; i += fvc8::kMarkerSlotElems; continue; }
		++t.notes;
		++i;
	}
	for (uint32_t i = durStart + fvc8::kMarkerSlotElems; i < st.elemCount; ++i) {
		if (fvc8::bitsDbl(elemAt(payload, i)) > 0.0) ++t.holds;
	}
	return t;
}

static std::vector<uint8_t> assembleContainer(const std::vector<std::vector<uint8_t>>& payloads,
		const std::vector<fvc8::ShardStats>& stats, const std::vector<int64_t>& secs) {
	const size_t sc = payloads.size();
	const uint64_t dataOffset = fvc8::kHeaderBytes + (uint64_t)sc * fvc8::kDirEntryBytes;
	uint64_t totalBytes = dataOffset;
	fvc8::U128 totalNotes;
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
	fvc8::putU64(file, totalNotes.lo);
	fvc8::putU64(file, totalNotes.hi);
	fvc8::putU64(file, dataOffset);
	fvc8::putU64(file, totalBytes);
	uint64_t off = dataOffset;
	for (size_t g = 0; g < sc; ++g) {
		const fvc8::U128 count(stats[g].noteCount);
		fvc8::putU64(file, (uint64_t)secs[g]);
		fvc8::putU64(file, count.lo);
		fvc8::putU64(file, count.hi);
		fvc8::putU64(file, off);
		fvc8::putU64(file, payloads[g].size());
		fvc8::putF64(file, stats[g].firstPos);
		fvc8::putF64(file, stats[g].lastPos);
		off += payloads[g].size();
	}
	for (size_t g = 0; g < sc; ++g) file.insert(file.end(), payloads[g].begin(), payloads[g].end());
	return file;
}

static void testIncrementMarkerIds() {
	CHECK(fvc8::kLaneIncrementMarker == 0x7FF000007FF00000ull);
	CHECK((fvc8::kLaneIncrementMarker >> 32) == 0x7FF00000ull);
	CHECK((fvc8::kLaneIncrementMarker & 0xFFFFFFFFull) == 0x7FF00000ull);
	CHECK(fvc8::kTypeIncrementMarker == 0x7FF0000000000000ull);
	CHECK((fvc8::kTypeIncrementMarker >> 32) == 0x7FF00000ull);
	CHECK((fvc8::kTypeIncrementMarker & 0xFFFFFFFFull) == 0u);
	CHECK(fvc8::kIndexIncrementMarker == 0x000000007FF00000ull);
	CHECK((fvc8::kIndexIncrementMarker >> 32) == 0u);
	CHECK((fvc8::kIndexIncrementMarker & 0xFFFFFFFFull) == 0x7FF00000ull);
	CHECK(fvc8::kNotePosMarker == 0x7FF0000000000001ull);
	CHECK((fvc8::kNotePosMarker >> 32) == 0x7FF00000ull);
	CHECK((fvc8::kNotePosMarker & 0xFFFFFFFFull) == 1u);
	CHECK(fvc8::kNoteDurMarker == 0xFFF0000000000000ull);
	CHECK((fvc8::kNoteDurMarker >> 32) == 0xFFF00000ull);
	CHECK((fvc8::kNoteDurMarker & 0xFFFFFFFFull) == 0u);
	CHECK(fvc8::kNotePosMarker != fvc8::kNoteDurMarker);
	CHECK(fvc8::kNotePosMarker != fvc8::kLaneIncrementMarker);
	CHECK(fvc8::kNotePosMarker != fvc8::kTypeIncrementMarker);
	CHECK(fvc8::kNotePosMarker != fvc8::kIndexIncrementMarker);
	CHECK(fvc8::kLaneIncrementMarker != fvc8::kTypeIncrementMarker);
	CHECK(fvc8::kLaneIncrementMarker != fvc8::kIndexIncrementMarker);
	CHECK(fvc8::kTypeIncrementMarker != fvc8::kIndexIncrementMarker);
	CHECK((fvc8::kLaneIncrementMarker & fvc8::kSignBit) == 0ull);
	CHECK((fvc8::kTypeIncrementMarker & fvc8::kSignBit) == 0ull);
	CHECK((fvc8::kIndexIncrementMarker & fvc8::kSignBit) == 0ull);
	CHECK((fvc8::kNotePosMarker & fvc8::kSignBit) == 0ull);
	CHECK((fvc8::kNoteDurMarker & fvc8::kSignBit) != 0ull);
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kLaneIncrementMarker)));
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kTypeIncrementMarker)));
	CHECK(fvc8::bitsDbl(fvc8::kIndexIncrementMarker) != 0.0);
	CHECK(fvc8::bitsDbl(fvc8::kIndexIncrementMarker) > 0.0);
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kNotePosMarker)));
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kNoteDurMarker)));
	CHECK(std::isnan(fvc8::bitsDbl(fvc8::kNotePosMarker)));
	CHECK(fvc8::bitsDbl(fvc8::kNoteDurMarker) < 0.0);
	CHECK(fvc8::kMarkerPadElems == 1u);
	CHECK(fvc8::kMarkerSlotElems == 2u);
	CHECK(fvc8::kFixedMarkerElems == 4u);
	CHECK(fvc8::shardElemCount(0, 0) == 4ull);
	CHECK(fvc8::shardElemCount(0, 3) == 10ull);
	CHECK(fvc8::shardElemCount(5, 2) == 18ull);
}

static void testLiteralInterleavedShape() {
	const uint64_t L = fvc8::kLaneIncrementMarker;
	const uint64_t T = fvc8::kTypeIncrementMarker;
	const uint64_t I = fvc8::kIndexIncrementMarker;
	const uint64_t P = fvc8::kNotePosMarker;
	const uint64_t D = fvc8::kNoteDurMarker;
	const std::vector<uint64_t> elems = {
		P, 0ull,
		L, 0ull, T, 0ull, I, 0ull,
		fvc8::dblBits(1.0), fvc8::dblBits(1.1), fvc8::dblBits(1.2),
		fvc8::dblBits(1.3),
		I, 0ull,
		fvc8::dblBits(1.4), fvc8::dblBits(1.5),
		I, 0ull,
		fvc8::dblBits(1.6),
		fvc8::dblBits(1.7),
		L, 0ull, T, 0ull, I, 0ull,
		fvc8::dblBits(1.8), fvc8::dblBits(1.9),
		I, 0ull,
		fvc8::dblBits(1.95),
		D, 0ull,
		fvc8::dblBits(0.0), fvc8::dblBits(0.0), fvc8::dblBits(0.0),
		fvc8::dblBits(0.25),
		fvc8::dblBits(0.0), fvc8::dblBits(0.0),
		fvc8::dblBits(0.5),
		fvc8::dblBits(0.0), fvc8::dblBits(0.0), fvc8::dblBits(0.0), fvc8::dblBits(0.0)
	};
	CHECK(elems.size() == 44);
	const std::vector<uint8_t> payload = buildShard(elems, 11, 2, 2, 5, 9, 1.0, 1.95);
	std::vector<fvc8::Note> out;
	fvc8::ShardStats st;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out, &st));
	CHECK(st.noteCount == 11);
	CHECK(st.laneRange == 2 && st.typeRange == 2 && st.indexRange == 5);
	CHECK(st.incrementCount == 9);
	CHECK(st.incrementCount == st.laneRange + st.typeRange + st.indexRange);
	CHECK(st.elemCount == 44);
	CHECK(fvc8::noteElemCount(st) == 22);
	CHECK(fvc8::partStartElem(st, fvc8::kPositionPart) == 0);
	CHECK(fvc8::partStartElem(st, fvc8::kDurationPart) == 31);
	CHECK(fvc8::partElemCount(st, fvc8::kPositionPart) == 31);
	CHECK(fvc8::partElemCount(st, fvc8::kDurationPart) == 13);
	CHECK(st.firstPos == 1.0 && st.lastPos == 1.95);
	CHECK(elemAt(payload, 0) == P);
	CHECK(elemAt(payload, 1) == 0ull);
	CHECK(elemAt(payload, 11) == fvc8::dblBits(1.3));
	CHECK(elemAt(payload, 12) == I);
	CHECK(elemAt(payload, 13) == 0ull);
	CHECK(elemAt(payload, 31) == D);
	CHECK(elemAt(payload, 32) == 0ull);
	CHECK(elemAt(payload, 36) == fvc8::dblBits(0.25));
	CHECK(elemAt(payload, 39) == fvc8::dblBits(0.5));
	CHECK(elemAt(payload, 43) == fvc8::dblBits(0.0));
	const MarkerTally tally = tallyMarkers(payload);
	CHECK(tally.lane == 2 && tally.type == 2 && tally.index == 5);
	CHECK(tally.notes == 11 && tally.holds == 2);
	CHECK(out.size() == 11);
	if (out.size() == 11) {
		static const uint32_t expIdx[11] = { 1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 0 };
		static const uint32_t expType[11] = { 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0 };
		static const uint32_t expLane[11] = { 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0 };
		bool fieldsOk = true;
		for (int i = 0; i < 11; ++i)
			if (out[(size_t)i].idx != expIdx[i] || out[(size_t)i].type() != expType[i] || out[(size_t)i].lane() != expLane[i]) fieldsOk = false;
		CHECK(fieldsOk);
		CHECK(out[3].dur == 0.25 && out[6].dur == 0.5);
		bool othersPlain = true;
		for (int i = 0; i < 11; ++i)
			if (i != 3 && i != 6 && out[(size_t)i].dur != 0.0) othersPlain = false;
		CHECK(othersPlain);
		CHECK(out[10].pos == 1.95);
	}

	std::vector<fvc8::Note> notes = {
		mk(1.0, 0.0, 1, 1, 1), mk(1.1, 0.0, 1, 1, 1), mk(1.2, 0.0, 1, 1, 1), mk(1.3, 0.25, 1, 1, 1),
		mk(1.4, 0.0, 2, 1, 1), mk(1.5, 0.0, 2, 1, 1),
		mk(1.6, 0.5, 3, 1, 1), mk(1.7, 0.0, 3, 1, 1),
		mk(1.8, 0.0, 4, 0, 0), mk(1.9, 0.0, 4, 0, 0),
		mk(1.95, 0.0, 0, 0, 0)
	};
	std::vector<uint8_t> enc;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), enc));
	fvc8::ShardStats es;
	CHECK(fvc8::parseShardHeader(enc.data(), enc.size(), es));
	CHECK(es.noteCount == 11);
	CHECK(es.laneRange == 2 && es.typeRange == 2 && es.indexRange == 5);
	CHECK(es.incrementCount <= 9);
	CHECK(es.incrementCount <= es.laneRange + es.typeRange + es.indexRange);
	CHECK(fvc8::noteElemCount(es) == 22);
	CHECK(es.elemCount == (2u + es.incrementCount) * fvc8::kMarkerSlotElems + fvc8::noteElemCount(es));
	CHECK(es.elemCount == fvc8::shardElemCount(es.incrementCount, es.noteCount));
	CHECK(enc.size() == fvc8::kShardHeaderBytes + (size_t)es.elemCount * 8u);
	CHECK(es.firstPos == 1.0 && es.lastPos == 1.95);
	CHECK(fvc8::partStartElem(es, fvc8::kDurationPart)
		== (1u + es.incrementCount) * fvc8::kMarkerSlotElems + es.noteCount);
	CHECK(elemAt(enc, 0) == P);
	CHECK(elemAt(enc, 1) == 0ull);
	CHECK(elemAt(enc, fvc8::partStartElem(es, fvc8::kDurationPart)) == D);
	CHECK(elemAt(enc, fvc8::partStartElem(es, fvc8::kDurationPart) + 1u) == 0ull);
	std::vector<fvc8::Note> back;
	CHECK(fvc8::decodeShard(enc.data(), enc.size(), back));
	CHECK(notesEq(sortedByPos(back), notes));
}

static void testMarkerSweep() {
	const std::vector<fvc8::Note> idxSweep = [&] {
		std::vector<fvc8::Note> v;
		for (int i = 0; i < 9; ++i)
			v.push_back(mk(0.0625 * (9 - i), 0.0, (uint32_t)i, 0, 0));
		return v;
	}();
	std::vector<uint8_t> p;
	CHECK(fvc8::encodeShard(idxSweep.data(), idxSweep.size(), p));
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(p.data(), p.size(), st));
	CHECK(st.laneRange == 1 && st.typeRange == 1 && st.indexRange == 9);
	CHECK(st.incrementCount == 8);
	CHECK(st.elemCount == 38);
	CHECK(fvc8::noteElemCount(st) == 18);
	CHECK(fvc8::partStartElem(st, fvc8::kPositionPart) == 0);
	CHECK(fvc8::partStartElem(st, fvc8::kDurationPart) == 27);
	CHECK(fvc8::partElemCount(st, fvc8::kPositionPart) == 27);
	CHECK(fvc8::partElemCount(st, fvc8::kDurationPart) == 11);
	CHECK(st.firstPos == 0.0625 && st.lastPos == 0.5625);
	const MarkerTally tIdx = tallyMarkers(p);
	CHECK(tIdx.lane == 0 && tIdx.type == 0 && tIdx.index == 8 && tIdx.notes == 9 && tIdx.holds == 0);
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeShard(p.data(), p.size(), out));
	CHECK(out.size() == 9);
	if (out.size() == 9) {
		bool sweepOk = true;
		for (int i = 0; i < 9; ++i)
			if (out[(size_t)i].idx != (uint32_t)i || out[(size_t)i].pos != 0.0625 * (9 - i)) sweepOk = false;
		CHECK(sweepOk);
		CHECK(elemAt(p, 0) == fvc8::kNotePosMarker);
		CHECK(elemAt(p, 1) == 0ull);
		CHECK(elemAt(p, 2) == fvc8::dblBits(0.5625));
		CHECK(elemAt(p, 3) == fvc8::kIndexIncrementMarker);
		CHECK(elemAt(p, 4) == 0ull);
		CHECK(elemAt(p, 5) == fvc8::dblBits(0.5));
		CHECK(elemAt(p, 26) == fvc8::dblBits(0.0625));
		CHECK(elemAt(p, 27) == fvc8::kNoteDurMarker);
		CHECK(elemAt(p, 28) == 0ull);
		CHECK(elemAt(p, 29) == fvc8::dblBits(0.0));
		CHECK(elemAt(p, 37) == fvc8::dblBits(0.0));
	}
	CHECK(notesEq(sortedByPos(out), sortedByPos(idxSweep)));

	std::vector<fvc8::Note> laneSweep = {
		mk(0.3, 0.0, 0, 0, 3), mk(0.1, 0.0, 0, 0, 1), mk(0.4, 0.0, 0, 0, 0), mk(0.2, 0.0, 0, 0, 2)
	};
	std::vector<uint8_t> pl;
	CHECK(fvc8::encodeShard(laneSweep.data(), laneSweep.size(), pl));
	fvc8::ShardStats ls;
	CHECK(fvc8::parseShardHeader(pl.data(), pl.size(), ls));
	CHECK(ls.laneRange == 4 && ls.typeRange == 1 && ls.indexRange == 1);
	CHECK(ls.incrementCount == 3);
	CHECK(ls.elemCount == 18);
	CHECK(ls.firstPos == 0.1 && ls.lastPos == 0.4);
	const MarkerTally tLane = tallyMarkers(pl);
	CHECK(tLane.lane == 3 && tLane.type == 0 && tLane.index == 0);
	std::vector<fvc8::Note> lout;
	CHECK(fvc8::decodeShard(pl.data(), pl.size(), lout));
	CHECK(notesEq(sortedByPos(lout), sortedByPos(laneSweep)));

	std::vector<fvc8::Note> blocks;
	double pos = 0.01;
	auto addBlockNote = [&](uint32_t idx, uint32_t type, uint32_t lane) {
		blocks.push_back(mk(pos, 0.0, idx, type, lane));
		pos += 0.01;
	};
	addBlockNote(0, 0, 0);
	for (int k = 8; k >= 1; --k) {
		addBlockNote((uint32_t)k, 1, 1);
		if (k == 7 || k == 3) addBlockNote(0, 0, 0);
		addBlockNote((uint32_t)k, 1, 1);
	}
	CHECK(blocks.size() == 19);
	std::vector<uint8_t> pb;
	CHECK(fvc8::encodeShard(blocks.data(), blocks.size(), pb));
	fvc8::ShardStats bs;
	CHECK(fvc8::parseShardHeader(pb.data(), pb.size(), bs));
	CHECK(bs.laneRange == 2 && bs.typeRange == 2 && bs.indexRange == 9);
	CHECK(bs.noteCount == 19);
	CHECK(bs.incrementCount == 10);
	CHECK(bs.incrementCount == (bs.laneRange - 1u) + (bs.typeRange - 1u) + (bs.indexRange - 1u));
	CHECK(bs.incrementCount <= bs.laneRange + bs.typeRange + bs.indexRange);
	CHECK(bs.elemCount == 62);
	CHECK(fvc8::noteElemCount(bs) == 38);
	const MarkerTally tb = tallyMarkers(pb);
	CHECK(tb.notes == 19 && tb.holds == 0);
	CHECK(notesEq(sortedByPos([&] {
		std::vector<fvc8::Note> o;
		fvc8::decodeShard(pb.data(), pb.size(), o);
		return o;
	}()), blocks));

	std::vector<fvc8::Note> chord = {
		mk(0.25, 0.0, 1, 0, 0),
		mk(0.5, 0.0, 3, 1, 0), mk(0.5, 0.0, 0, 0, 1), mk(0.5, 0.0, 2, 0, 0),
		mk(0.75, 0.0, 3, 1, 1)
	};
	std::vector<uint8_t> pc;
	CHECK(fvc8::encodeShard(chord.data(), chord.size(), pc));
	std::vector<fvc8::Note> cout;
	CHECK(fvc8::decodeShard(pc.data(), pc.size(), cout));
	CHECK(notesEq(sortedByPos(cout), chord));
}

static void testRoundTrip() {
	std::vector<fvc8::Note> notes = {
		mk(0.125, 0.0, 0, 0, 0), mk(0.125, 0.0, 1, 0, 0),
		mk(0.25, 0.5, 2, 0, 0), mk(0.25, 0.0, 3, 0, 0),
		mk(0.5, 0.0, 0, 1, 1),
		mk(0.75, 1.25, 1, 1, 1),
		mk(0.875, 0.0, 2, 0, 0), mk(0.875, 0.0, 0, 0, 0),
		mk(0.95, 0.25, 3, 2, 1)
	};
	std::vector<uint8_t> payload;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), payload));
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
	CHECK(st.noteCount == notes.size());
	CHECK(st.laneRange == 2);
	CHECK(st.typeRange == 3);
	CHECK(st.indexRange == 4);
	CHECK(st.firstPos == 0.125);
	CHECK(st.lastPos == 0.95);
	CHECK(fvc8::noteElemCount(st) == 18);
	CHECK(st.elemCount == (2u + st.incrementCount) * fvc8::kMarkerSlotElems + fvc8::noteElemCount(st));
	CHECK(st.elemCount == fvc8::shardElemCount(st.incrementCount, st.noteCount));
	CHECK(payload.size() == fvc8::kShardHeaderBytes + (size_t)st.elemCount * 8u);
	CHECK(fvc8::partStartElem(st, fvc8::kDurationPart)
		== (1u + st.incrementCount) * fvc8::kMarkerSlotElems + st.noteCount);
	CHECK(fvc8::partElemCount(st, fvc8::kDurationPart) == fvc8::kMarkerSlotElems + st.noteCount);
	const uint64_t naive = fvc8::markerCost(sortedByPos(notes), st.laneRange, st.typeRange, st.indexRange);
	CHECK(naive == 19);
	CHECK(st.incrementCount < naive);
	CHECK(st.incrementCount <= st.laneRange + st.typeRange + st.indexRange + 8);
	const MarkerTally tally = tallyMarkers(payload);
	CHECK(tally.lane + tally.type + tally.index == st.incrementCount);
	CHECK(tally.notes == 9 && tally.holds == 3);

	std::vector<uint8_t> again;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), again));
	CHECK(again == payload);

	std::vector<fvc8::Note> decoded;
	fvc8::ShardStats st2;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), decoded, &st2));
	CHECK(decoded.size() == notes.size());
	CHECK(st2.elemCount == st.elemCount && st2.incrementCount == st.incrementCount);
	CHECK(notesEq(sortedByPos(decoded), notes));
	CHECK(notesEq(sortedByPos(decoded), sortedByPos(notes)));

	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(notes, file));
	std::vector<fvc8::Note> fout;
	CHECK(fvc8::decodeFile(file.data(), file.size(), fout));
	CHECK(notesEq(sortedByPos(fout), sortedByPos(notes)));

	std::vector<fvc8::Note> tiny = { mk(1.0, 0.0, 0, 0, 0), mk(1.5, 0.0, 2, 0, 1) };
	std::vector<uint8_t> tinyPayload;
	CHECK(fvc8::encodeShard(tiny.data(), tiny.size(), tinyPayload));
	fvc8::ShardStats ts;
	CHECK(fvc8::parseShardHeader(tinyPayload.data(), tinyPayload.size(), ts));
	CHECK(ts.laneRange == 2);
	CHECK(ts.typeRange == 1);
	CHECK(ts.indexRange == 3);
	CHECK(ts.elemCount == 14);
	CHECK(ts.incrementCount == 3);
	CHECK(fvc8::noteElemCount(ts) == 4);
	CHECK(fvc8::partStartElem(ts, fvc8::kDurationPart) == 10);
	CHECK(elemAt(tinyPayload, 0) == fvc8::kNotePosMarker);
	CHECK(elemAt(tinyPayload, 1) == 0ull);
	CHECK(elemAt(tinyPayload, 2) == fvc8::dblBits(1.0));
	CHECK(elemAt(tinyPayload, 3) == fvc8::kLaneIncrementMarker);
	CHECK(elemAt(tinyPayload, 4) == 0ull);
	CHECK(elemAt(tinyPayload, 5) == fvc8::kIndexIncrementMarker);
	CHECK(elemAt(tinyPayload, 6) == 0ull);
	CHECK(elemAt(tinyPayload, 7) == fvc8::kIndexIncrementMarker);
	CHECK(elemAt(tinyPayload, 8) == 0ull);
	CHECK(elemAt(tinyPayload, 9) == fvc8::dblBits(1.5));
	CHECK(elemAt(tinyPayload, 10) == fvc8::kNoteDurMarker);
	CHECK(elemAt(tinyPayload, 11) == 0ull);
	CHECK(elemAt(tinyPayload, 12) == fvc8::dblBits(0.0));
	CHECK(elemAt(tinyPayload, 13) == fvc8::dblBits(0.0));
	std::vector<fvc8::Note> tinyOut;
	CHECK(fvc8::decodeShard(tinyPayload.data(), tinyPayload.size(), tinyOut));
	CHECK(tinyOut.size() == 2);
	CHECK(noteEq(tinyOut[0], tiny[0]));
	CHECK(noteEq(tinyOut[1], tiny[1]));
}

static void testRangeWrapAndDurationPart() {
	std::vector<fvc8::Note> notes = {
		mk(0.1, 0.0, 3, 0, 0), mk(0.2, 0.0, 0, 0, 0), mk(0.3, 0.0, 2, 0, 0)
	};
	std::vector<uint8_t> payload;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), payload));
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
	CHECK(st.indexRange == 4);
	CHECK(st.incrementCount == 3);
	CHECK(st.incrementCount <= st.indexRange);
	CHECK(st.elemCount == 16);
	CHECK(elemAt(payload, 0) == fvc8::kNotePosMarker);
	CHECK(elemAt(payload, 1) == 0ull);
	CHECK(elemAt(payload, 2) == fvc8::dblBits(0.2));
	CHECK(elemAt(payload, 3) == fvc8::kIndexIncrementMarker);
	CHECK(elemAt(payload, 4) == 0ull);
	CHECK(elemAt(payload, 5) == fvc8::kIndexIncrementMarker);
	CHECK(elemAt(payload, 6) == 0ull);
	CHECK(elemAt(payload, 7) == fvc8::dblBits(0.3));
	CHECK(elemAt(payload, 8) == fvc8::kIndexIncrementMarker);
	CHECK(elemAt(payload, 9) == 0ull);
	CHECK(elemAt(payload, 10) == fvc8::dblBits(0.1));
	CHECK(elemAt(payload, 11) == fvc8::kNoteDurMarker);
	CHECK(elemAt(payload, 12) == 0ull);
	CHECK(elemAt(payload, 13) == fvc8::dblBits(0.0));
	CHECK(elemAt(payload, 14) == fvc8::dblBits(0.0));
	CHECK(elemAt(payload, 15) == fvc8::dblBits(0.0));
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out));
	CHECK(out.size() == 3);
	CHECK(out[0].idx == 0 && out[1].idx == 2 && out[2].idx == 3);
	CHECK(out[0].lane() == 0 && out[1].lane() == 0 && out[2].lane() == 0);
	CHECK(out[0].type() == 0 && out[1].type() == 0 && out[2].type() == 0);
	CHECK(notesEq(sortedByPos(out), notes));

	std::vector<fvc8::Note> cyc = {
		mk(0.01, 0.0, 0, 0, 0), mk(0.02, 0.0, 3, 0, 0), mk(0.03, 0.0, 1, 0, 0), mk(0.04, 0.0, 2, 0, 0)
	};
	std::vector<uint8_t> cp;
	CHECK(fvc8::encodeShard(cyc.data(), cyc.size(), cp));
	fvc8::ShardStats cs;
	CHECK(fvc8::parseShardHeader(cp.data(), cp.size(), cs));
	CHECK(cs.indexRange == 4);
	CHECK(cs.incrementCount == 3);
	CHECK(cs.elemCount == (2u + cs.incrementCount) * fvc8::kMarkerSlotElems + 2u * cs.noteCount);
	std::vector<fvc8::Note> cout;
	CHECK(fvc8::decodeShard(cp.data(), cp.size(), cout));
	CHECK(notesEq(sortedByPos(cout), cyc));
	{
		const uint64_t I = fvc8::kIndexIncrementMarker;
		const uint64_t P = fvc8::kNotePosMarker;
		const uint64_t D = fvc8::kNoteDurMarker;
		const std::vector<uint64_t> wrapElems = {
			P, 0ull, I, 0ull, I, 0ull, I, 0ull, fvc8::dblBits(0.1), I, 0ull, I, 0ull, fvc8::dblBits(0.2),
			D, 0ull, fvc8::dblBits(0.25), fvc8::dblBits(0.75)
		};
		std::vector<uint8_t> wp = buildShard(wrapElems, 2, 1, 1, 4, 5, 0.1, 0.2);
		std::vector<fvc8::Note> wout;
		CHECK(fvc8::decodeShard(wp.data(), wp.size(), wout));
		CHECK(wout.size() == 2);
		CHECK(wout[0].idx == 3 && wout[1].idx == 1);
		CHECK(wout[0].pos == 0.1 && wout[0].dur == 0.25);
		CHECK(wout[1].pos == 0.2 && wout[1].dur == 0.75);
	}

	std::vector<fvc8::Note> holds = {
		mk(1.25, 0.0, 0, 0, 0),
		mk(1.3, 0.75, 0, 0, 0)
	};
	std::vector<uint8_t> hp;
	CHECK(fvc8::encodeShard(holds.data(), holds.size(), hp));
	fvc8::ShardStats hs;
	CHECK(fvc8::parseShardHeader(hp.data(), hp.size(), hs));
	CHECK(hs.elemCount == 8);
	CHECK(hs.incrementCount == 0);
	CHECK(fvc8::noteElemCount(hs) == 4);
	CHECK(fvc8::partStartElem(hs, fvc8::kDurationPart) == 4);
	CHECK(hp.size() == fvc8::kShardHeaderBytes + 8 * 8);
	CHECK(elemAt(hp, 0) == fvc8::kNotePosMarker);
	CHECK(elemAt(hp, 1) == 0ull);
	const uint64_t plainBits = elemAt(hp, 2);
	const uint64_t holdPosBits = elemAt(hp, 3);
	const uint64_t durMarker = elemAt(hp, 4);
	CHECK(elemAt(hp, 5) == 0ull);
	const uint64_t plainDurBits = elemAt(hp, 6);
	const uint64_t holdDurBits = elemAt(hp, 7);
	CHECK((plainBits & fvc8::kSignBit) == 0ull);
	CHECK(fvc8::bitsDbl(plainBits) == 1.25);
	CHECK((holdPosBits & fvc8::kSignBit) == 0ull);
	CHECK(fvc8::bitsDbl(holdPosBits) == 1.3);
	CHECK(durMarker == fvc8::kNoteDurMarker);
	CHECK(fvc8::bitsDbl(plainDurBits) == 0.0);
	CHECK(fvc8::bitsDbl(holdDurBits) == 0.75);
	CHECK((holdDurBits & fvc8::kSignBit) == 0ull);
	std::vector<fvc8::Note> hout;
	CHECK(fvc8::decodeShard(hp.data(), hp.size(), hout));
	CHECK(hout.size() == 2);
	CHECK(hout[0].dur == 0.0 && hout[1].dur == 0.75);
	CHECK(hout[1].pos == 1.3);
}

static void testRangesFromActualValues() {
	std::vector<fvc8::Note> flat;
	for (int i = 0; i < 100; ++i) flat.push_back(mk(0.001 * i, 0.0, 0, 0, 0));
	std::vector<uint8_t> fp;
	CHECK(fvc8::encodeShard(flat.data(), flat.size(), fp));
	fvc8::ShardStats fs;
	CHECK(fvc8::parseShardHeader(fp.data(), fp.size(), fs));
	CHECK(fs.laneRange == 1 && fs.typeRange == 1 && fs.indexRange == 1);
	CHECK(fs.incrementCount == 0);
	CHECK(fs.elemCount == 204);
	CHECK(fvc8::partStartElem(fs, fvc8::kPositionPart) == 0);
	CHECK(fvc8::partStartElem(fs, fvc8::kDurationPart) == 102);
	CHECK(fp.size() == fvc8::kShardHeaderBytes + 204 * 8);
	CHECK(elemAt(fp, 0) == fvc8::kNotePosMarker);
	CHECK(elemAt(fp, 1) == 0ull);
	CHECK(elemAt(fp, 102) == fvc8::kNoteDurMarker);
	CHECK(elemAt(fp, 103) == 0ull);
	CHECK(elemAt(fp, 203) == fvc8::dblBits(0.0));
	std::vector<fvc8::Note> fout;
	CHECK(fvc8::decodeShard(fp.data(), fp.size(), fout));
	CHECK(notesEq(fout, flat));

	std::vector<fvc8::Note> oneHold = { mk(1.0, 0.5, 0, 0, 0) };
	std::vector<uint8_t> oneHoldBytes;
	CHECK(fvc8::encodeShard(oneHold.data(), oneHold.size(), oneHoldBytes));
	CHECK(oneHoldBytes.size() == fvc8::kShardHeaderBytes + 48);

	std::vector<fvc8::Note> sparse = { mk(1.0, 0.0, 5, 0, 0) };
	std::vector<uint8_t> sp;
	CHECK(fvc8::encodeShard(sparse.data(), sparse.size(), sp));
	fvc8::ShardStats ss;
	CHECK(fvc8::parseShardHeader(sp.data(), sp.size(), ss));
	CHECK(ss.indexRange == 6);
	CHECK(ss.incrementCount == 5);
	CHECK(ss.elemCount == 16);
	CHECK(ss.elemCount == (2u + ss.incrementCount) * fvc8::kMarkerSlotElems + 2u * ss.noteCount);
	CHECK(elemAt(sp, 0) == fvc8::kNotePosMarker);
	CHECK(elemAt(sp, 1) == 0ull);
	for (int i = 0; i < 5; ++i) {
		CHECK(elemAt(sp, (size_t)(2 + 2 * i)) == fvc8::kIndexIncrementMarker);
		CHECK(elemAt(sp, (size_t)(3 + 2 * i)) == 0ull);
	}
	CHECK(elemAt(sp, 12) == fvc8::dblBits(1.0));
	CHECK(elemAt(sp, 13) == fvc8::kNoteDurMarker);
	CHECK(elemAt(sp, 14) == 0ull);
	CHECK(elemAt(sp, 15) == fvc8::dblBits(0.0));

	std::vector<fvc8::Note> clamped = {
		mk(-3.5, -1.0, 0, 0, 0),
		mk(std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), 0, 0, 0),
		mk(0.25, std::numeric_limits<double>::quiet_NaN(), 0, 0xFF000005u, 0x1FFu)
	};
	std::vector<uint8_t> cp;
	CHECK(fvc8::encodeShard(clamped.data(), clamped.size(), cp));
	fvc8::ShardStats cst;
	CHECK(fvc8::parseShardHeader(cp.data(), cp.size(), cst));
	CHECK(cst.typeRange == 6 && cst.laneRange == 256 && cst.indexRange == 1);
	CHECK(cst.incrementCount == 5 + 255);
	CHECK(cst.elemCount == (2u + cst.incrementCount) * fvc8::kMarkerSlotElems + 2u * cst.noteCount);
	std::vector<fvc8::Note> cout;
	CHECK(fvc8::decodeShard(cp.data(), cp.size(), cout));
	CHECK(cout.size() == 3);
	CHECK(cout[0].pos == 0.0 && cout[0].dur == 0.0);
	CHECK(cout[1].pos == 0.0 && cout[1].dur == 0.0);
	CHECK(cout[2].pos == 0.25 && cout[2].dur == 0.0);
	CHECK(cout[2].type() == 5u);
	CHECK(cout[2].lane() == 0xFFu);

	{
		std::vector<fvc8::Note> huge = { mk(1.0, 0.0, 0xFFFFFFFEu, 0, 0) };
		std::vector<uint8_t> hp;
		CHECK(!fvc8::encodeShard(huge.data(), huge.size(), hp));
		std::vector<fvc8::Note> maxIdx = { mk(1.0, 0.0, 0xFFFFFFFFu, 0, 0) };
		CHECK(!fvc8::encodeShard(maxIdx.data(), maxIdx.size(), hp));
		const double markerPosVal = fvc8::bitsDbl(fvc8::kIndexIncrementMarker);
		CHECK(markerPosVal > 0.0);
		std::vector<fvc8::Note> idPos = { mk(markerPosVal, 0.0, 0, 0, 0) };
		CHECK(!fvc8::encodeShard(idPos.data(), idPos.size(), hp));
		idPos[0] = mk(markerPosVal, 0.25, 0, 0, 0);
		std::vector<uint8_t> idPosBytes;
		CHECK(!fvc8::encodeFile(idPos, idPosBytes));
	}

	std::vector<uint8_t> empty;
	CHECK(fvc8::encodeShard(nullptr, 0, empty));
	CHECK(empty.size() == fvc8::kShardHeaderBytes + 32);
	std::vector<fvc8::Note> eout;
	fvc8::ShardStats es;
	CHECK(fvc8::decodeShard(empty.data(), empty.size(), eout, &es));
	CHECK(eout.empty());
	CHECK(es.noteCount == 0 && es.elemCount == 4 && es.incrementCount == 0);
	CHECK(es.laneRange == 1 && es.typeRange == 1 && es.indexRange == 1);
	CHECK(es.firstPos == 0.0 && es.lastPos == 0.0);
	CHECK(fvc8::partStartElem(es, fvc8::kPositionPart) == 0);
	CHECK(fvc8::partStartElem(es, fvc8::kDurationPart) == 2);
	CHECK(fvc8::partElemCount(es, fvc8::kPositionPart) == 2);
	CHECK(fvc8::partElemCount(es, fvc8::kDurationPart) == 2);
	CHECK(elemAt(empty, 0) == fvc8::kNotePosMarker);
	CHECK(elemAt(empty, 1) == 0ull);
	CHECK(elemAt(empty, 2) == fvc8::kNoteDurMarker);
	CHECK(elemAt(empty, 3) == 0ull);
}

static void testCorruptionRejected() {
	const uint64_t L = fvc8::kLaneIncrementMarker;
	const uint64_t T = fvc8::kTypeIncrementMarker;
	const uint64_t I = fvc8::kIndexIncrementMarker;
	const uint64_t P = fvc8::kNotePosMarker;
	const uint64_t D = fvc8::kNoteDurMarker;
	std::vector<fvc8::Note> notes = {
		mk(1.0, 0.5, 0, 0, 0), mk(1.5, 0.0, 1, 1, 1)
	};
	std::vector<uint8_t> p;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), p));
	std::vector<fvc8::Note> out;
	fvc8::ShardStats st;
	const fvc8::ShardStats good = [&] {
		fvc8::ShardStats g;
		fvc8::parseShardHeader(p.data(), p.size(), g);
		return g;
	}();
	CHECK(good.laneRange == 2 && good.typeRange == 2 && good.indexRange == 2);
	CHECK(good.incrementCount == 3);
	CHECK(good.elemCount == 14);
	CHECK(good.noteCount == 2);
	CHECK(fvc8::partStartElem(good, fvc8::kPositionPart) == 0);
	CHECK(fvc8::partStartElem(good, fvc8::kDurationPart) == 10);
	CHECK(fvc8::partElemCount(good, fvc8::kPositionPart) == 10);
	CHECK(fvc8::partElemCount(good, fvc8::kDurationPart) == 4);
	CHECK(elemAt(p, 0) == P);
	CHECK(elemAt(p, 1) == 0ull);
	CHECK(elemAt(p, 2) == fvc8::dblBits(1.0));
	CHECK(elemAt(p, 3) == L);
	CHECK(elemAt(p, 4) == 0ull);
	CHECK(elemAt(p, 5) == T);
	CHECK(elemAt(p, 6) == 0ull);
	CHECK(elemAt(p, 7) == I);
	CHECK(elemAt(p, 8) == 0ull);
	CHECK(elemAt(p, 9) == fvc8::dblBits(1.5));
	CHECK(elemAt(p, 10) == D);
	CHECK(elemAt(p, 11) == 0ull);
	CHECK(elemAt(p, 12) == fvc8::dblBits(0.5));
	CHECK(elemAt(p, 13) == fvc8::dblBits(0.0));

	CHECK(!fvc8::decodeShard(p.data(), p.size() - 1, out));
	CHECK(!fvc8::decodeShard(p.data(), p.size() - 8, out));
	{
		std::vector<uint8_t> b = p;
		b.insert(b.end(), 8, 0u);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		fvc8::writeU32At(b, 0, 2u + good.incrementCount + 2u * good.noteCount);
		b.resize(b.size() - 8u);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
	}
	CHECK(!fvc8::decodeShard(p.data(), 16, out));
	CHECK(!fvc8::parseShardHeader(p.data(), p.size() - 1, st));
	{
		std::vector<uint8_t> b = p;
		b[fvc8::kShardHeaderBytes] ^= 1u;
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		const size_t durByte = fvc8::kShardHeaderBytes + (size_t)fvc8::partStartElem(good, fvc8::kDurationPart) * 8u;
		b[durByte] ^= 1u;
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}

	auto corruptU32 = [&](size_t at, uint32_t value) {
		std::vector<uint8_t> b = p;
		fvc8::writeU32At(b, at, value);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	};
	corruptU32(8, 0);
	corruptU32(12, 0);
	corruptU32(16, 0);
	corruptU32(8, 257);
	corruptU32(12, 0x1000001u);
	corruptU32(20, 2);
	corruptU32(20, 5);
	corruptU32(0, good.elemCount + 1);
	corruptU32(0, good.elemCount - 1);
	corruptU32(4, good.noteCount + 1);
	corruptU32(4, 0);
	corruptU32(4, 1);
	{
		std::vector<uint8_t> b = p;
		fvc8::writeU32At(b, 4, good.noteCount - 1);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	auto corruptElem = [&](uint32_t at, uint64_t value) {
		std::vector<uint8_t> b = p;
		std::memcpy(b.data() + fvc8::kShardHeaderBytes + (size_t)at * 8u, &value, 8);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	};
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
	corruptElem(0, 0ull);
	corruptElem(0, L);
	corruptElem(0, T);
	corruptElem(0, I);
	corruptElem(0, D);
	corruptElem(0, fvc8::dblBits(1.0));
	corruptElem(1, 1ull);
	corruptElem(1, fvc8::kSignBit);
	corruptElem(1, L);
	corruptElem(1, P);
	corruptElem(1, D);
	corruptElem(1, fvc8::dblBits(1.0));
	corruptElem(2, 0ull);
	corruptElem(2, fvc8::kSignBit);
	corruptElem(2, fvc8::dblBits(-1.0));
	corruptElem(2, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	corruptElem(2, P);
	corruptElem(2, fvc8::dblBits(std::numeric_limits<double>::infinity()));
	corruptElem(2, D);
	corruptElem(2, I);
	corruptElem(3, 0ull);
	corruptElem(3, fvc8::kSignBit);
	corruptElem(3, fvc8::dblBits(-1.0));
	corruptElem(3, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	corruptElem(3, fvc8::dblBits(2.0));
	corruptElem(3, fvc8::dblBits(1.0));
	corruptElem(3, P);
	corruptElem(3, D);
	corruptElem(4, 1ull);
	corruptElem(4, fvc8::kSignBit);
	corruptElem(4, fvc8::dblBits(0.5));
	corruptElem(4, L);
	corruptElem(4, I);
	corruptElem(4, P);
	corruptElem(4, D);
	corruptElem(5, 0ull);
	corruptElem(5, P);
	corruptElem(5, D);
	corruptElem(6, 1ull);
	corruptElem(6, fvc8::kSignBit);
	corruptElem(6, L);
	corruptElem(6, P);
	corruptElem(6, D);
	corruptElem(7, 0ull);
	corruptElem(7, P);
	corruptElem(7, D);
	corruptElem(8, 1ull);
	corruptElem(8, fvc8::kSignBit);
	corruptElem(8, I);
	corruptElem(8, P);
	corruptElem(8, D);
	corruptElem(9, 0ull);
	corruptElem(9, fvc8::kSignBit);
	corruptElem(9, fvc8::dblBits(-0.25));
	corruptElem(9, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	corruptElem(9, fvc8::dblBits(std::numeric_limits<double>::infinity()));
	corruptElem(9, P);
	corruptElem(9, D);
	corruptElem(9, I);
	corruptElem(10, 0ull);
	corruptElem(10, P);
	corruptElem(10, L);
	corruptElem(10, T);
	corruptElem(10, I);
	corruptElem(10, fvc8::dblBits(0.0));
	corruptElem(11, 1ull);
	corruptElem(11, fvc8::kSignBit);
	corruptElem(11, D);
	corruptElem(11, P);
	corruptElem(11, I);
	corruptElem(12, fvc8::kSignBit);
	corruptElem(12, fvc8::dblBits(-0.5));
	corruptElem(12, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	corruptElem(12, fvc8::dblBits(std::numeric_limits<double>::infinity()));
	corruptElem(12, P);
	corruptElem(12, D);
	corruptElem(12, L);
	corruptElem(13, fvc8::kSignBit);
	corruptElem(13, fvc8::dblBits(-0.0));
	corruptElem(13, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	corruptElem(13, P);
	corruptElem(13, D);
	{
		const std::vector<uint64_t> oldV7 = {
			P, L, T, I, fvc8::dblBits(1.0), fvc8::dblBits(1.5),
			D, fvc8::dblBits(0.5), fvc8::dblBits(0.0), 0ull
		};
		std::vector<uint8_t> b = buildShard(oldV7, 2, 2, 2, 2, 3, 1.0, 1.5);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
	}
	{
		const std::vector<uint64_t> unpadded = {
			P, L, T, I, fvc8::dblBits(1.0), fvc8::dblBits(1.5),
			D, fvc8::dblBits(0.5), fvc8::dblBits(0.0)
		};
		std::vector<uint8_t> b = buildShard(unpadded, 2, 2, 2, 2, 3, 1.0, 1.5);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
	}

	{
		std::vector<uint8_t> b = buildShard({ fvc8::dblBits(2.0), fvc8::dblBits(1.0) }, 2, 1, 1, 1, 0, 2.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}

	auto minimal = [](uint32_t noteCount, const std::vector<uint64_t>& elems, double firstPos, double lastPos) {
		return buildShard(elems, noteCount, 1, 1, 1, 0, firstPos, lastPos);
	};
	{
		std::vector<uint8_t> b = minimal(1, { 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { L, 0ull, D, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), 0ull, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), P, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), L, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(out.size() == 1 && out[0].pos == 1.0 && out[0].dur == 0.0);
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(-1.0), D, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::kSignBit, D, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()), D, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, P, D, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(-0.5) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::kSignBit }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(std::numeric_limits<double>::infinity()) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.5);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(0.0) }, 9.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(0.0) },
			std::numeric_limits<double>::quiet_NaN(), 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(0.0), fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = buildShard({ P, 0ull, L, 0ull, fvc8::dblBits(1.0), fvc8::dblBits(1.1), D, 0ull },
			1, 1, 1, 1, 1, 1.0, 1.1);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = buildShard({ P, 0ull, L, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(0.0) },
			1, 2, 1, 1, 1, 1.0, 1.0);
		CHECK(fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(out.size() == 1 && out[0].lane() == 1 && out[0].pos == 1.0 && out[0].dur == 0.0);
	}
	{
		std::vector<uint8_t> b = buildShard({ P, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(0.0) },
			1, 2, 1, 1, 1, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(0, { P, 0ull, D, 0ull }, 0.0, 0.0);
		CHECK(fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(out.empty());
	}
	{
		std::vector<uint8_t> b = minimal(0, {}, 0.0, 0.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(0, { P, 0ull, D, 0ull }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(0, { P, 0ull, D, 0ull, fvc8::dblBits(0.0) }, 0.0, 0.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = buildShard({ P, 0ull, L, 0ull, D, 0ull }, 0, 2, 1, 1, 1, 0.0, 0.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = minimal(2, { P, 0ull, fvc8::dblBits(0.9), fvc8::dblBits(0.1), D, 0ull,
			fvc8::dblBits(0.25), fvc8::dblBits(0.5) }, 0.1, 0.9);
		CHECK(fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(out.size() == 2);
		CHECK(out[0].pos == 0.9 && out[0].dur == 0.25);
		CHECK(out[1].pos == 0.1 && out[1].dur == 0.5);
	}
	{
		std::vector<uint8_t> b = minimal(2, { P, 0ull, fvc8::dblBits(1.0), fvc8::dblBits(2.0), D, 0ull,
			fvc8::dblBits(0.0), fvc8::dblBits(0.75) }, 1.0, 2.0);
		CHECK(fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(out.size() == 2 && out[0].pos == 1.0 && out[0].dur == 0.0);
		CHECK(out[1].pos == 2.0 && out[1].dur == 0.75);
	}
	{
		std::vector<uint8_t> b = minimal(1, { P, 0ull, fvc8::dblBits(1.0), D, 0ull, fvc8::dblBits(0.0) }, 1.0, 1.5);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = buildShard({ P, 0ull, I, 0ull, fvc8::dblBits(1.0), T, 0ull, D, 0ull,
			fvc8::dblBits(0.0) }, 1, 1, 1, 2, 2, 1.0, 1.0);
		CHECK(fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(out.size() == 1 && out[0].idx == 1 && out[0].type() == 0);
		std::vector<uint8_t> bad = buildShard({ P, 0ull, I, 0ull, fvc8::dblBits(1.0), T, 0ull, D, 0ull,
			fvc8::dblBits(0.0) }, 1, 1, 1, 2, 1, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(bad.data(), bad.size(), out));
	}
}

static void testNotePacking() {
	CHECK(sizeof(fvc8::Note) == 24);
	fvc8::Note n = mk(1.5, 0.25, 0x11223344u, 0xABCDEFu, 0x5Au);
	CHECK(n.pos == 1.5 && n.dur == 0.25 && n.idx == 0x11223344u);
	CHECK(n.kindLo == ((0xABCDEFu << 8) | 0x5Au));
	CHECK(n.lane() == 0x5Au && n.type() == 0xABCDEFu);
	n.kindLo = 0x12345678u;
	CHECK(n.lane() == 0x78u && n.type() == 0x123456u);
	fvc8::Note t;
	t.setKind(0x1FFFFFFu, 0x1FFu);
	CHECK(t.type() == 0xFFFFFFu && t.lane() == 0xFFu && t.idx == 0u);
}

static uint32_t refMarkerHits(uint32_t cur, uint32_t target, uint32_t range) {
	if (range <= 1u) return 0u;
	return target >= cur ? target - cur : (uint32_t)(range - (cur - target));
}
static uint32_t refMarkerCounter(uint32_t target, uint32_t range) {
	if (range <= 1u) return 0u;
	return target < range ? target : target % range;
}
static void testMarkerCostParity() {
	const std::vector<fvc8::Note> seq = {
		mk(0.1, 0.0, 3, 5, 2), mk(0.2, 0.0, 1, 0, 0), mk(0.3, 0.0, 7, 2, 1)
	};
	for (uint32_t lr : { 0u, 1u, 2u, 3u, 8u }) {
		for (uint32_t tr : { 0u, 1u, 2u, 3u, 8u }) {
			for (uint32_t ir : { 0u, 1u, 2u, 4u, 8u }) {
				uint32_t lane = 0, type = 0, idx = 0;
				uint64_t cost = 0;
				for (const fvc8::Note& n : seq) {
					cost += (uint64_t)refMarkerHits(lane, n.lane(), lr)
						+ (uint64_t)refMarkerHits(type, n.type(), tr)
						+ (uint64_t)refMarkerHits(idx, n.idx, ir);
					lane = refMarkerCounter(n.lane(), lr);
					type = refMarkerCounter(n.type(), tr);
					idx = refMarkerCounter(n.idx, ir);
				}
				CHECK(fvc8::markerCost(seq, lr, tr, ir) == cost);
			}
		}
	}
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
	CHECK(file.size() >= fvc8::kHeaderBytes);
	CHECK(std::memcmp(file.data(), "FVC8", 4) == 0);
	const uint8_t zstdMagic[4] = { 0x28, 0xB5, 0x2F, 0xFD };
	CHECK(std::search(file.begin(), file.end(), zstdMagic, zstdMagic + 4) == file.end());
	CHECK((uint16_t)(file[4] | ((uint16_t)file[5] << 8)) == fvc8::kVersion);
	CHECK(fvc8::kVersion == 11);
	for (uint16_t badVersion : { (uint16_t)0, (uint16_t)1, (uint16_t)2, (uint16_t)4, (uint16_t)6, (uint16_t)7, (uint16_t)9, (uint16_t)10 }) {
		std::vector<uint8_t> bad = file;
		bad[4] = (uint8_t)(badVersion & 0xFFu);
		bad[5] = (uint8_t)(badVersion >> 8);
		std::vector<fvc8::Note> badOut;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), badOut));
	}

	uint32_t shardCount = 0;
	fvc8::U128 totalNotes;
	CHECK(fvc8::parseFile(file.data(), file.size(), shardCount, totalNotes));
	CHECK(shardCount == 1);
	CHECK(totalNotes == 5);
	CHECK(fvc8::getU64(file.data() + 40) == fvc8::kHeaderBytes + shardCount * fvc8::kDirEntryBytes);

	fvc8::DirEntry e0;
	CHECK(fvc8::dirEntryAt(file.data(), file.size(), 0, e0));
	CHECK(e0.sec == 0 && e0.noteCount == 5 && e0.firstPos == 0.125 && e0.lastPos == 2.25);
	CHECK(e0.payloadOffset == fvc8::kHeaderBytes + fvc8::kDirEntryBytes);
	CHECK(e0.payloadOffset + e0.payloadBytes == file.size());

	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(decoded.size() == 5);
	CHECK(notesEq(sortedByPos(decoded), sortedByPos(notes)));
	{
		const uint8_t* payload = file.data() + e0.payloadOffset;
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(payload, (size_t)e0.payloadBytes, st));
		std::vector<fvc8::Note> sn;
		CHECK(fvc8::decodeShard(payload, (size_t)e0.payloadBytes, sn));
		uint64_t holds = 0;
		for (const fvc8::Note& n : sn) if (n.dur > 0.0) ++holds;
		CHECK(holds == 1);
		CHECK(st.noteCount == 5);
		CHECK(st.elemCount == (2u + st.incrementCount) * fvc8::kMarkerSlotElems + 2u * st.noteCount);
		CHECK(fvc8::noteElemCount(st) == st.noteCount * 2u);
		const uint32_t durStart = fvc8::partStartElem(st, fvc8::kDurationPart);
		CHECK(durStart == (1u + st.incrementCount) * fvc8::kMarkerSlotElems + st.noteCount);
		CHECK(fvc8::partElemCount(st, fvc8::kPositionPart) == durStart);
		CHECK(fvc8::partElemCount(st, fvc8::kDurationPart) == fvc8::kMarkerSlotElems + st.noteCount);
		CHECK(fvc8::partData(payload, st, fvc8::kPositionPart) == payload + fvc8::kShardHeaderBytes);
		CHECK(fvc8::partData(payload, st, fvc8::kDurationPart)
			== payload + fvc8::kShardHeaderBytes + (size_t)durStart * 8u);
		CHECK(fvc8::getU64(fvc8::partData(payload, st, fvc8::kPositionPart)) == fvc8::kNotePosMarker);
		CHECK(fvc8::getU64(fvc8::partData(payload, st, fvc8::kDurationPart)) == fvc8::kNoteDurMarker);
		CHECK((uint64_t)fvc8::noteElemCount(st) * 8ull == (uint64_t)sn.size() * 16ull);
	}
	{
		bool secOk = true;
		for (uint32_t s = 0; s < shardCount; ++s) {
			fvc8::DirEntry es;
			CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, es));
			std::vector<fvc8::Note> sn;
			if (!fvc8::decodeShard(file.data() + es.payloadOffset, (size_t)es.payloadBytes, sn)) secOk = false;
			double mn = 0.0, mx = 0.0;
			for (size_t k = 0; k < sn.size(); ++k) {
				if (k == 0 || sn[k].pos < mn) mn = sn[k].pos;
				if (k == 0 || sn[k].pos > mx) mx = sn[k].pos;
			}
			if (sn.empty() || es.sec != fvc8::secondOf(mn) || es.firstPos != mn || es.lastPos != mx) secOk = false;
		}
		CHECK(secOk);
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
		std::vector<fvc8::Note> oa, ob;
		CHECK(fvc8::decodeFile(fa.data(), fa.size(), oa));
		CHECK(fvc8::decodeFile(fb.data(), fb.size(), ob));
		CHECK(notesEq(sortedByPos(oa), sortedByPos(a)));
		CHECK(notesEq(sortedByPos(ob), sortedByPos(b)));
		CHECK(!notesEq(sortedByPos(oa), sortedByPos(ob)));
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
		// 128-bit count arithmetic carries and borrows across the 2^64 boundary.
		CHECK(fvc8::U128(0xFFFFFFFFFFFFFFFFull, 0) + fvc8::U128(1) == fvc8::U128(0, 1));
		CHECK(fvc8::U128(0, 1) - fvc8::U128(1) == fvc8::U128(0xFFFFFFFFFFFFFFFFull, 0));
		CHECK(fvc8::U128(5, 1) > fvc8::U128(0xFFFFFFFFFFFFFFFFull, 0));
		CHECK(fvc8::U128(5, 0) < fvc8::U128(0, 1));
	}

	{
		// Header totalNotes is two 64-bit words: values past 2^64 parse.
		std::vector<uint8_t> bigHeader = emptyFile;
		const uint64_t bigLo = 7;
		const uint64_t bigHi = 1;
		std::memcpy(bigHeader.data() + 24, &bigLo, 8);
		std::memcpy(bigHeader.data() + 32, &bigHi, 8);
		fvc8::U128 bigNotes;
		CHECK(fvc8::parseFile(bigHeader.data(), bigHeader.size(), shardCount, bigNotes));
		CHECK(bigNotes.lo == bigLo && bigNotes.hi == bigHi);
		CHECK(bigNotes != totalNotes);
		std::vector<fvc8::Note> bigOut;
		CHECK(!fvc8::decodeFile(bigHeader.data(), bigHeader.size(), bigOut));
		CHECK(bigOut.empty());
	}

	{
		std::vector<uint8_t> bad = file;
		bad[0] = 'X';
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		bad.resize(bad.size() - 1);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		fvc8::writeU32At(bad, 12, 99);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		bad[4] = 8;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		bad[8] = 1;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		fvc8::writeU32At(bad, 16, 40);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		bad[20] = 1;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t huge = 0xFFFFFFFFull;
		std::memcpy(bad.data() + 24, &huge, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t weird = fvc8::getU64(bad.data() + 40) + 8;
		std::memcpy(bad.data() + 40, &weird, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const double wrongFirst = 0.5;
		std::memcpy(bad.data() + fvc8::kHeaderBytes + 40, &wrongFirst, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const double wrongLast = 0.6;
		std::memcpy(bad.data() + fvc8::kHeaderBytes + 48, &wrongLast, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t wrongSec = 1;
		std::memcpy(bad.data() + fvc8::kHeaderBytes, &wrongSec, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t wrongCount = 4;
		std::memcpy(bad.data() + fvc8::kHeaderBytes + 8, &wrongCount, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t highWord = 1;
		std::memcpy(bad.data() + fvc8::kHeaderBytes + 16, &highWord, 8);
		fvc8::DirEntry heavy;
		CHECK(fvc8::dirEntryAt(bad.data(), bad.size(), 0, heavy));
		CHECK(heavy.noteCount == fvc8::U128(5, 1));
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t wrongBytes = fvc8::getU64(bad.data() + fvc8::kHeaderBytes + 32) - 8;
		std::memcpy(bad.data() + fvc8::kHeaderBytes + 32, &wrongBytes, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t wrongOff = fvc8::getU64(bad.data() + fvc8::kHeaderBytes + 24) + 8;
		std::memcpy(bad.data() + fvc8::kHeaderBytes + 24, &wrongOff, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t wrongTotal = e0.noteCount.lo - 1;
		std::memcpy(bad.data() + 24, &wrongTotal, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t huge = 0xFFFFFFFFFFFFFFFFull;
		std::memcpy(bad.data() + fvc8::kHeaderBytes + 24, &huge, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t hugeHi = 1;
		std::memcpy(bad.data() + 32, &hugeHi, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
}

static void checkOrderPath(const std::vector<fvc8::Note>& notes, const char* label) {
	std::vector<uint8_t> payload;
	const bool encoded = fvc8::encodeShard(notes.data(), notes.size(), payload);
	CHECK(encoded);
	if (!encoded) { std::printf("  (order path %s failed to encode)\n", label); return; }
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
	CHECK(st.noteCount == notes.size());
	uint32_t holds = 0;
	for (const fvc8::Note& n : notes) if (n.dur > 0.0) ++holds;
	CHECK(st.elemCount == (2u + st.incrementCount) * fvc8::kMarkerSlotElems + 2u * st.noteCount);
	CHECK(fvc8::partStartElem(st, fvc8::kDurationPart)
		== (1u + st.incrementCount) * fvc8::kMarkerSlotElems + st.noteCount);
	const std::vector<fvc8::Note> posOrder = sortedByPos(notes);
	const uint64_t naive = fvc8::markerCost(posOrder, st.laneRange, st.typeRange, st.indexRange);
	CHECK((uint64_t)st.incrementCount <= naive);
	const MarkerTally tally = tallyMarkers(payload);
	CHECK(tally.lane + tally.type + tally.index == st.incrementCount);
	CHECK(tally.notes == notes.size() && tally.holds == holds);
	double mn = posOrder[0].pos, mx = posOrder[0].pos;
	for (const fvc8::Note& n : posOrder) {
		if (n.pos < mn) mn = n.pos;
		if (n.pos > mx) mx = n.pos;
	}
	CHECK(st.firstPos == mn && st.lastPos == mx);
	std::vector<fvc8::Note> out;
	const bool decoded = fvc8::decodeShard(payload.data(), payload.size(), out);
	CHECK(decoded);
	CHECK(out.size() == notes.size());
	CHECK(notesEq(sortedByPos(out), posOrder));
}

static void testOrderPaths() {
	std::vector<fvc8::Note> p1 = {
		mk(0.1, 0.0, 2, 1, 1),
		mk(0.2, 0.0, 4, 0, 0), mk(0.2, 0.0, 1, 1, 1), mk(0.2, 0.0, 3, 0, 0),
		mk(0.3, 0.0, 0, 0, 0),
		mk(0.4, 0.0, 4, 1, 0),
		mk(0.5, 0.0, 2, 1, 1),
		mk(0.6, 0.0, 3, 1, 1),
		mk(0.7, 0.0, 1, 0, 0),
		mk(0.8, 0.0, 0, 1, 1),
		mk(0.9, 0.0, 4, 0, 1)
	};
	checkOrderPath(p1, "note-DP");
	{
		std::vector<uint8_t> payload;
		CHECK(fvc8::encodeShard(p1.data(), p1.size(), payload));
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
		CHECK(st.laneRange == 2 && st.typeRange == 2 && st.indexRange == 5);
		CHECK(st.incrementCount < fvc8::markerCost(p1, st.laneRange, st.typeRange, st.indexRange));
	}

	std::vector<fvc8::Note> p2;
	auto addRun = [&](double at, std::initializer_list<fvc8::Note> run) {
		for (fvc8::Note n : run) { n.pos = at; p2.push_back(n); }
	};
	addRun(0.1, { mk(0, 0.0, 2, 1, 1), mk(0, 0.0, 0, 0, 0), mk(0, 0.0, 4, 1, 0) });
	addRun(0.2, { mk(0, 0.0, 3, 0, 1), mk(0, 0.0, 1, 1, 1) });
	addRun(0.3, { mk(0, 0.0, 0, 0, 0) });
	addRun(0.4, { mk(0, 0.0, 4, 1, 1), mk(0, 0.0, 2, 0, 0), mk(0, 0.0, 1, 1, 0) });
	addRun(0.5, { mk(0, 0.0, 3, 1, 1) });
	addRun(0.6, { mk(0, 0.0, 0, 1, 0), mk(0, 0.0, 2, 0, 1) });
	addRun(0.7, { mk(0, 0.0, 4, 0, 0) });
	addRun(0.8, { mk(0, 0.0, 1, 0, 1) });
	CHECK(p2.size() == 14);
	checkOrderPath(p2, "run-DP");
	{
		std::vector<uint8_t> payload;
		CHECK(fvc8::encodeShard(p2.data(), p2.size(), payload));
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
		CHECK(st.incrementCount < fvc8::markerCost(p2, st.laneRange, st.typeRange, st.indexRange));
	}

	std::vector<fvc8::Note> p3;
	uint32_t rng = 0x9E3779B9u;
	auto nextRng = [&]() { rng = rng * 1664525u + 1013904223u; return rng; };
	for (int i = 0; i < 10; ++i) p3.push_back(mk(0.02 * (i + 1), 0.0, nextRng() % 6u, nextRng() % 2u, nextRng() % 4u));
	for (int i = 0; i < 5; ++i) {
		const double at = 0.3 + 0.05 * i;
		p3.push_back(mk(at, 0.0, nextRng() % 6u, nextRng() % 2u, nextRng() % 4u));
		p3.push_back(mk(at, 0.0, nextRng() % 6u, nextRng() % 2u, nextRng() % 4u));
	}
	CHECK(p3.size() == 20);
	checkOrderPath(p3, "heuristic");
	{
		std::vector<uint8_t> payload;
		CHECK(fvc8::encodeShard(p3.data(), p3.size(), payload));
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
		CHECK(st.incrementCount <= fvc8::markerCost(p3, st.laneRange, st.typeRange, st.indexRange));
		CHECK(st.incrementCount < fvc8::markerCost(p3, st.laneRange, st.typeRange, st.indexRange));
	}

	std::vector<fvc8::Note> p4;
	for (int i = 0; i < 600; ++i) {
		const double at = 0.0015 * (i + 1);
		const double dur = (i % 13 == 0) ? 0.0625 : 0.0;
		p4.push_back(mk(at, dur, nextRng() % 6u, nextRng() % 2u, nextRng() % 4u));
	}
	checkOrderPath(p4, "heuristic-large");
	{
		std::vector<uint8_t> payload;
		CHECK(fvc8::encodeShard(p4.data(), p4.size(), payload));
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
		CHECK(st.laneRange == 4 && st.typeRange == 2);
		CHECK(st.incrementCount < fvc8::markerCost(p4, st.laneRange, st.typeRange, st.indexRange));
	}

	{
		std::vector<fvc8::Note> p5;
		uint32_t r5 = 0x12345678u;
		for (int i = 0; i < 2000; ++i) {
			r5 = r5 * 1664525u + 1013904223u;
			const uint32_t idx = (uint32_t)((uint32_t)i * 7919u % 2000u);
			const uint32_t lane = (r5 >> 8) & 3u;
			const uint32_t type = (r5 >> 16) & 1u;
			p5.push_back(mk(0.001 * (i + 1), (i % 50 == 0) ? 0.0625 : 0.0, idx, type, lane));
		}
		checkOrderPath(p5, "greedy-cap");
		std::vector<uint8_t> payload;
		CHECK(fvc8::encodeShard(p5.data(), p5.size(), payload));
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
		CHECK(st.laneRange == 4 && st.typeRange == 2 && st.indexRange == 2000);
		CHECK(st.incrementCount <= fvc8::markerCost(p5, st.laneRange, st.typeRange, st.indexRange));
		CHECK(fvc8::noteElemCount(st) == p5.size() * 2u);
		CHECK(st.elemCount == (2u + st.incrementCount) * fvc8::kMarkerSlotElems + fvc8::noteElemCount(st));
	}
}

static uint64_t bruteMinMarkerCost(const std::vector<fvc8::Note>& notes, bool wholeRunsOnly,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange) {
	const size_t n = notes.size();
	std::vector<size_t> runBegin, runEnd;
	for (size_t i = 0; i < n; ) {
		size_t j = i + 1;
		while (j < n && notes[j].pos == notes[i].pos) ++j;
		runBegin.push_back(i);
		runEnd.push_back(j);
		i = j;
	}
	const size_t runs = runBegin.size();
	uint64_t best = ~(uint64_t)0;
	std::vector<fvc8::Note> seq;
	if (wholeRunsOnly) {
		std::vector<size_t> perm(runs);
		for (size_t r = 0; r < runs; ++r) perm[r] = r;
		do {
			seq.clear();
			for (size_t r : perm)
				seq.insert(seq.end(), notes.begin() + (long)runBegin[r], notes.begin() + (long)runEnd[r]);
			const uint64_t c = fvc8::markerCost(seq, laneRange, typeRange, indexRange);
			if (c < best) best = c;
		} while (std::next_permutation(perm.begin(), perm.end()));
		return best;
	}
	std::vector<size_t> perm(n);
	for (size_t i = 0; i < n; ++i) perm[i] = i;
	do {
		bool ok = true;
		for (size_t i = 0; i < n && ok; ++i)
			for (size_t j = i + 1; j < n; ++j)
				if (notes[i].pos == notes[j].pos) {
					size_t pi = 0, pj = 0;
					for (size_t k = 0; k < n; ++k) {
						if (perm[k] == i) pi = k;
						if (perm[k] == j) pj = k;
					}
					if (pi > pj) { ok = false; break; }
				}
		if (!ok) continue;
		seq.resize(n);
		for (size_t k = 0; k < n; ++k) seq[k] = notes[perm[k]];
		const uint64_t c = fvc8::markerCost(seq, laneRange, typeRange, indexRange);
		if (c < best) best = c;
	} while (std::next_permutation(perm.begin(), perm.end()));
	return best;
}

static void testOrderOptimality() {
	uint32_t rng = 0x51ED270Bu;
	auto nextRng = [&]() { rng = rng * 1664525u + 1013904223u; return rng; };

	int noteCases = 0, noteWins = 0;
	for (int iter = 0; iter < 30; ++iter) {
		const uint32_t n = 4u + (nextRng() % 5u);
		std::vector<fvc8::Note> notes;
		for (uint32_t i = 0; i < n; ++i) {
			const uint32_t slot = nextRng() % 3u;
			notes.push_back(mk(0.1 + 0.1 * slot, 0.0, nextRng() % 5u, nextRng() % 2u, nextRng() % 3u));
		}
		const std::vector<fvc8::Note> posOrder = sortedByPos(notes);
		uint32_t lr = 1, tr = 1, ir = 1;
		for (const fvc8::Note& q : posOrder) {
			lr = std::max(lr, q.lane() + 1u);
			tr = std::max(tr, q.type() + 1u);
			ir = std::max(ir, q.idx + 1u);
		}
		std::vector<uint8_t> payload;
		CHECK(fvc8::encodeShard(notes.data(), notes.size(), payload));
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
		CHECK(st.laneRange == lr && st.typeRange == tr && st.indexRange == ir);
		const uint64_t brute = bruteMinMarkerCost(posOrder, false, lr, tr, ir);
		CHECK((uint64_t)st.incrementCount == brute);
		if (brute < fvc8::markerCost(posOrder, lr, tr, ir)) ++noteWins;
		std::vector<fvc8::Note> out;
		CHECK(fvc8::decodeShard(payload.data(), payload.size(), out));
		CHECK(notesEq(sortedByPos(out), posOrder));
		++noteCases;
	}
	CHECK(noteCases == 30);
	CHECK(noteWins >= 15);

	int runCases = 0, runWins = 0;
	for (int iter = 0; iter < 16; ++iter) {
		const uint32_t runs = 5u + (nextRng() % 2u);
		std::vector<fvc8::Note> notes;
		for (uint32_t r = 0; r < runs; ++r) {
			const uint32_t len = 3u + (nextRng() % 3u);
			for (uint32_t k = 0; k < len; ++k)
				notes.push_back(mk(0.05 * (r + 1), 0.0, nextRng() % 5u, nextRng() % 2u, nextRng() % 3u));
		}
		CHECK(notes.size() > 13);
		const std::vector<fvc8::Note> posOrder = sortedByPos(notes);
		uint32_t lr = 1, tr = 1, ir = 1;
		for (const fvc8::Note& q : posOrder) {
			lr = std::max(lr, q.lane() + 1u);
			tr = std::max(tr, q.type() + 1u);
			ir = std::max(ir, q.idx + 1u);
		}
		std::vector<uint8_t> payload;
		CHECK(fvc8::encodeShard(notes.data(), notes.size(), payload));
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
		const uint64_t brute = bruteMinMarkerCost(posOrder, true, lr, tr, ir);
		CHECK((uint64_t)st.incrementCount == brute);
		if (brute < fvc8::markerCost(posOrder, lr, tr, ir)) ++runWins;
		std::vector<fvc8::Note> out;
		CHECK(fvc8::decodeShard(payload.data(), payload.size(), out));
		CHECK(notesEq(sortedByPos(out), posOrder));
		++runCases;
	}
	CHECK(runCases == 16);
	CHECK(runWins >= 8);

	{
		std::vector<fvc8::Note> flat;
		for (int i = 0; i < 20; ++i) flat.push_back(mk(0.02 * (i + 1), 0.0, 0, 0, 0));
		std::vector<uint8_t> payload;
		CHECK(fvc8::encodeShard(flat.data(), flat.size(), payload));
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
		CHECK(st.laneRange == 1 && st.typeRange == 1 && st.indexRange == 1);
		CHECK(st.incrementCount == 0);
		CHECK(st.elemCount == 44);
		CHECK(fvc8::noteElemCount(st) == 40);
	}

	{
		std::vector<fvc8::Note> big;
		for (int r = 0; r < 12; ++r) {
			for (int k = 0; k < 200; ++k) {
				const double at = 0.07 * (r + 1);
				big.push_back(mk(at, (k % 25 == 0) ? 0.03125 : 0.0, nextRng() % 6u, nextRng() % 2u, nextRng() % 4u));
			}
		}
		CHECK(big.size() == 2400);
		checkOrderPath(big, "run-DP-large");
	}
}

static void testFuzzRoundTrip() {
	uint32_t rng = 0xC0FFEE01u;
	auto nextRng = [&]() { rng = rng * 1664525u + 1013904223u; return rng; };
	uint64_t totalNotes = 0, totalMarkers = 0, totalNaive = 0, totalNoteElems = 0;
	bool allOk = true;
	for (int iter = 0; iter < 30 && allOk; ++iter) {
		const uint32_t n = (iter == 0) ? 0u : 1u + (nextRng() % 90u);
		const uint32_t secs = 1u + (nextRng() % 4u);
		const uint32_t lanes = 1u + (nextRng() % 9u);
		const uint32_t types = 1u + (nextRng() % 3u);
		const uint32_t idxs = 1u + (nextRng() % 10u);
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
			notes.push_back(mk(pos, dur, nextRng() % idxs, nextRng() % types, nextRng() % lanes));
		}
		std::vector<fvc8::Note> expect = sortedByPos(normalized(notes));
		std::vector<uint8_t> file;
		if (!fvc8::encodeFile(notes, file)) { CHECK(!"fuzz encodeFile failed"); allOk = false; break; }
		std::vector<uint8_t> fileAgain;
		if (!fvc8::encodeFile(notes, fileAgain) || fileAgain != file) { CHECK(!"fuzz encode not deterministic"); allOk = false; break; }
		std::vector<fvc8::Note> decoded;
		if (!fvc8::decodeFile(file.data(), file.size(), decoded)) { CHECK(!"fuzz decodeFile failed"); allOk = false; break; }
		if (!notesEq(sortedByPos(decoded), expect)) { CHECK(!"fuzz round-trip mismatch"); allOk = false; break; }
		++gChecks;

		std::vector<uint8_t> file2;
		std::vector<fvc8::Note> decoded2;
		if (!fvc8::encodeFile(decoded, file2) || !fvc8::decodeFile(file2.data(), file2.size(), decoded2)
				|| !notesEq(sortedByPos(decoded2), expect)) {
			CHECK(!"fuzz re-encode mismatch");
			allOk = false;
			break;
		}
		++gChecks;

		uint32_t shardCount = 0;
		fvc8::U128 total;
		if (!fvc8::parseFile(file.data(), file.size(), shardCount, total) || total != fvc8::U128((uint64_t)expect.size())) {
			CHECK(!"fuzz parseFile mismatch");
			allOk = false;
			break;
		}
		for (uint32_t s = 0; s < shardCount && allOk; ++s) {
			fvc8::DirEntry e;
			if (!fvc8::dirEntryAt(file.data(), file.size(), s, e)) { CHECK(!"fuzz dirEntryAt failed"); allOk = false; break; }
			std::vector<fvc8::Note> shardNotes;
			fvc8::ShardStats st;
			if (!fvc8::decodeShard(file.data() + e.payloadOffset, (size_t)e.payloadBytes, shardNotes, &st)) {
				CHECK(!"fuzz decodeShard failed");
				allOk = false;
				break;
			}
			const std::vector<fvc8::Note> shardSorted = sortedByPos(shardNotes);
			uint32_t maxLane = 0, maxType = 0, maxIdx = 0;
			for (const fvc8::Note& x : shardSorted) {
				maxLane = std::max(maxLane, x.lane());
				maxType = std::max(maxType, x.type());
				maxIdx = std::max(maxIdx, x.idx);
			}
			if (shardSorted.empty() || fvc8::secondOf(shardSorted.front().pos) != e.sec) {
				CHECK(!"fuzz shard sec mismatch");
				allOk = false;
			}
			if (st.laneRange != maxLane + 1u || st.typeRange != maxType + 1u || st.indexRange != maxIdx + 1u) {
				CHECK(!"fuzz range mismatch");
				allOk = false;
			}
			if (st.firstPos != shardSorted.front().pos || st.lastPos != shardSorted.back().pos) {
				CHECK(!"fuzz stats mismatch");
				allOk = false;
			}
			if (st.elemCount != (2u + st.incrementCount) * fvc8::kMarkerSlotElems + 2u * st.noteCount) {
				CHECK(!"fuzz element accounting mismatch");
				allOk = false;
			}
			if (fvc8::noteElemCount(st) != 2u * st.noteCount) {
				CHECK(!"fuzz note element count mismatch");
				allOk = false;
			}
			const uint32_t durStart = fvc8::partStartElem(st, fvc8::kDurationPart);
			if (fvc8::partStartElem(st, fvc8::kPositionPart) != 0
					|| durStart != (1u + st.incrementCount) * fvc8::kMarkerSlotElems + st.noteCount
					|| fvc8::partElemCount(st, fvc8::kPositionPart) != durStart
					|| fvc8::partElemCount(st, fvc8::kDurationPart) != fvc8::kMarkerSlotElems + st.noteCount) {
				CHECK(!"fuzz part offset mismatch");
				allOk = false;
			}
			const uint8_t* payload = file.data() + e.payloadOffset;
			if (fvc8::getU64(fvc8::partData(payload, st, fvc8::kPositionPart)) != fvc8::kNotePosMarker
					|| fvc8::getU64(fvc8::partData(payload, st, fvc8::kDurationPart)) != fvc8::kNoteDurMarker) {
				CHECK(!"fuzz part marker mismatch");
				allOk = false;
			}
			if (fvc8::getU64(fvc8::partData(payload, st, fvc8::kPositionPart) + 8) != 0ull
					|| fvc8::getU64(fvc8::partData(payload, st, fvc8::kDurationPart) + 8) != 0ull) {
				CHECK(!"fuzz pad mismatch");
				allOk = false;
			}
			const uint64_t naive = fvc8::markerCost(shardSorted, st.laneRange, st.typeRange, st.indexRange);
			if ((uint64_t)st.incrementCount > naive) {
				CHECK(!"fuzz markers worse than position order");
				allOk = false;
			}
			totalNotes += st.noteCount;
			totalMarkers += st.incrementCount;
			totalNaive += naive;
			totalNoteElems += (uint64_t)st.elemCount - ((uint64_t)st.incrementCount + 2ull) * (uint64_t)fvc8::kMarkerSlotElems;
		}
		if (!allOk) break;
	}
	CHECK(allOk);
	CHECK(totalNotes > 1000);
	CHECK(totalNoteElems == totalNotes * 2ull);
	CHECK(totalMarkers < totalNaive);
	std::printf("  [fuzz] 30 random charts: %llu notes, %llu markers (position order: %llu)\n",
		(unsigned long long)totalNotes, (unsigned long long)totalMarkers, (unsigned long long)totalNaive);
}

static void logFirstShards(const char* label, const std::vector<uint8_t>& file, uint32_t limit) {
	uint32_t sc = 0;
	fvc8::U128 tn;
	if (!fvc8::parseFile(file.data(), file.size(), sc, tn)) return;
	std::printf("  [shards] %s: %u shard(s), %llu notes, %llu bytes (%.3f bytes/note)\n",
		label, sc, (unsigned long long)tn.lo, (unsigned long long)file.size(),
		tn.lo ? (double)file.size() / (double)tn.lo : 0.0);
	std::printf("  [shards] idx notes holds noteElems markers payload noteBytes payload/note\n");
	for (uint32_t s = 0; s < sc && s < limit; ++s) {
		fvc8::DirEntry e;
		fvc8::ShardStats st;
		if (!fvc8::dirEntryAt(file.data(), file.size(), s, e)) return;
		if (!fvc8::parseShardHeader(file.data() + e.payloadOffset, (size_t)e.payloadBytes, st)) return;
		std::vector<fvc8::Note> sn;
		if (!fvc8::decodeShard(file.data() + e.payloadOffset, (size_t)e.payloadBytes, sn)) return;
		uint32_t holds = 0;
		for (const fvc8::Note& n : sn) if (n.dur > 0.0) ++holds;
		std::printf("  [shards] %3u %5u %5u %9u %7u %7llu %9llu %12.3f\n", s, st.noteCount, holds,
			fvc8::noteElemCount(st), st.incrementCount, (unsigned long long)e.payloadBytes,
			(unsigned long long)fvc8::noteElemCount(st) * 8ull,
			(double)e.payloadBytes / (double)st.noteCount);
	}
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
	uint64_t markers = 0, naive = 0;
	{
		uint32_t sc = 0;
		fvc8::U128 tn;
		CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
		std::vector<fvc8::Note> dec;
		CHECK(fvc8::decodeFile(file.data(), file.size(), dec));
		std::vector<fvc8::Note> sorted = sortedByPos(dec);
		for (uint32_t s = 0; s < sc; ++s) {
			fvc8::DirEntry e;
			CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, e));
			std::vector<fvc8::Note> sn;
			fvc8::ShardStats st;
			CHECK(fvc8::decodeShard(file.data() + e.payloadOffset, (size_t)e.payloadBytes, sn, &st));
			markers += st.incrementCount;
			naive += fvc8::markerCost(sortedByPos(sn), st.laneRange, st.typeRange, st.indexRange);
		}
		CHECK(dec.size() == notes.size());
	}
	const uint64_t budget4k = (uint64_t)notes.size() * 16ull + (uint64_t)(2u * fvc8::kMarkerSlotElems) * 8ull;
	const uint64_t headers4k = fvc8::kHeaderBytes + fvc8::kDirEntryBytes + fvc8::kShardHeaderBytes;
	std::printf("  [size] 2000-note 4K chart: %llu bytes (%.3f bytes/note), note elements %llu B (16.000/note + 2 part marker slots), %llu markers (position order: %llu)\n",
		(unsigned long long)file.size(), (double)file.size() / (double)notes.size(),
		(unsigned long long)budget4k, (unsigned long long)markers, (unsigned long long)naive);
	logFirstShards("2000-note 4K", file, 4);
	CHECK(markers < naive);
	CHECK(markers <= 8);
	CHECK(file.size() == budget4k + markers * (uint64_t)fvc8::kMarkerSlotElems * 8ull + headers4k);
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(decoded.size() == notes.size());
	CHECK(notesEq(sortedByPos(decoded), notes));

	std::vector<fvc8::Note> nine;
	for (int i = 0; i < 4000; ++i) {
		const double pos = 0.25 * (i / 36) + 0.001 * (i % 36) + 0.0001;
		const uint32_t idx = (uint32_t)(i % 9);
		const double dur = (i % 20 == 0) ? 0.0625 : 0.0;
		nine.push_back(mk(pos, dur, idx, 0, idx));
	}
	std::vector<uint8_t> nineFile;
	CHECK(fvc8::encodeFile(nine, nineFile));
	uint64_t nineMarkers = 0, nineNaive = 0;
	{
		uint32_t sc = 0;
		fvc8::U128 tn;
		CHECK(fvc8::parseFile(nineFile.data(), nineFile.size(), sc, tn));
		CHECK(tn == fvc8::U128((uint64_t)nine.size()));
		for (uint32_t s = 0; s < sc; ++s) {
			fvc8::DirEntry e;
			CHECK(fvc8::dirEntryAt(nineFile.data(), nineFile.size(), s, e));
			std::vector<fvc8::Note> sn;
			fvc8::ShardStats st;
			CHECK(fvc8::decodeShard(nineFile.data() + e.payloadOffset, (size_t)e.payloadBytes, sn, &st));
			nineMarkers += st.incrementCount;
			nineNaive += fvc8::markerCost(sortedByPos(sn), st.laneRange, st.typeRange, st.indexRange);
			CHECK(st.incrementCount <= st.laneRange + st.typeRange + st.indexRange);
		}
	}
	const uint64_t budget9k = (uint64_t)nine.size() * 16ull + (uint64_t)(2u * fvc8::kMarkerSlotElems) * 8ull;
	const uint64_t headers9k = fvc8::kHeaderBytes + fvc8::kDirEntryBytes + fvc8::kShardHeaderBytes;
	std::printf("  [size] 4000-note 9-key chart: %llu bytes (%.3f bytes/note), note elements %llu B (16.000/note + 2 part marker slots), %llu markers (position order: %llu)\n",
		(unsigned long long)nineFile.size(), (double)nineFile.size() / (double)nine.size(),
		(unsigned long long)budget9k, (unsigned long long)nineMarkers, (unsigned long long)nineNaive);
	logFirstShards("4000-note 9-key", nineFile, 4);
	CHECK(nineMarkers < nineNaive);
	CHECK(nineMarkers <= 24);
	CHECK(nineFile.size() == budget9k + nineMarkers * (uint64_t)fvc8::kMarkerSlotElems * 8ull + headers9k);
	std::vector<fvc8::Note> nineDecoded;
	CHECK(fvc8::decodeFile(nineFile.data(), nineFile.size(), nineDecoded));
	CHECK(notesEq(sortedByPos(nineDecoded), nine));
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
		CHECK(fvc8::encodeShard(groups[g].data(), groups[g].size(), payloads[g]));
		CHECK(fvc8::parseShardHeader(payloads[g].data(), payloads[g].size(), stats[g]));
		CHECK(stats[g].elemCount == (2u + stats[g].incrementCount) * fvc8::kMarkerSlotElems + 2u * stats[g].noteCount);
		CHECK(fvc8::partStartElem(stats[g], fvc8::kDurationPart)
			== (1u + stats[g].incrementCount) * fvc8::kMarkerSlotElems + stats[g].noteCount);
		CHECK(fvc8::getU64(fvc8::partData(payloads[g].data(), stats[g], fvc8::kPositionPart)) == fvc8::kNotePosMarker);
		CHECK(fvc8::getU64(fvc8::partData(payloads[g].data(), stats[g], fvc8::kDurationPart)) == fvc8::kNoteDurMarker);
	}
	const uint64_t dataOffset = fvc8::kHeaderBytes + 3ull * fvc8::kDirEntryBytes;
	std::vector<uint8_t> file = assembleContainer(payloads, stats, secs);
	std::vector<fvc8::Note> expected = s0;
	expected.insert(expected.end(), s1.begin(), s1.end());
	expected.insert(expected.end(), s2.begin(), s2.end());
	{
		std::vector<fvc8::Note> out;
		CHECK(fvc8::decodeFile(file.data(), file.size(), out));
		CHECK(notesEq(sortedByPos(out), sortedByPos(expected)));
	}
	for (uint16_t oldVer : { (uint16_t)1, (uint16_t)2, (uint16_t)7, (uint16_t)9, (uint16_t)10 }) {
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
		std::memcpy(bad.data() + fvc8::kHeaderBytes + fvc8::kDirEntryBytes + 24, &sharedOff, 8);
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), out));
	}
	{
		std::vector<uint8_t> trailing = file;
		trailing.push_back(0);
		const uint64_t newTotal = trailing.size();
		std::memcpy(trailing.data() + 48, &newTotal, 8);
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
		CHECK(fvc8::encodeShard(one.data(), one.size(), op));
		CHECK(fvc8::parseShardHeader(op.data(), op.size(), ost));
		std::vector<std::vector<uint8_t>> ap = { op, op };
		std::vector<fvc8::ShardStats> as = { ost, ost };
		std::vector<int64_t> asec = { 0, 0 };
		std::vector<uint8_t> alias = assembleContainer(ap, as, asec);
		const uint64_t aliasOffset = fvc8::kHeaderBytes + 2ull * fvc8::kDirEntryBytes;
		std::memcpy(alias.data() + fvc8::kHeaderBytes + fvc8::kDirEntryBytes + 24, &aliasOffset, 8);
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
		std::vector<fvc8::Note> out = { mk(9.0, 0.0, 0, 0, 0) };
		CHECK(fvc8::decodeFile(ef.data(), ef.size(), out));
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
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(tn == fvc8::U128((uint64_t)notes.size()));
	CHECK(sc == 3);
	uint64_t noteElems = 0, partMarkers = 0, markers = 0, holds = 0, sumNotes = 0;
	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		fvc8::ShardStats st;
		CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, e));
		CHECK(fvc8::parseShardHeader(file.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
		CHECK(st.noteCount > 0 && st.noteCount <= fvc8::kShardNoteBudget);
		CHECK(st.incrementCount <= 64);
		CHECK(e.noteCount == fvc8::U128((uint64_t)st.noteCount));
		CHECK(e.sec == fvc8::secondOf(st.firstPos));
		CHECK(st.elemCount == (2u + st.incrementCount) * fvc8::kMarkerSlotElems + 2u * st.noteCount);
		CHECK(fvc8::noteElemCount(st) == 2u * st.noteCount);
		const uint8_t* payload = file.data() + e.payloadOffset;
		const uint32_t durStart = fvc8::partStartElem(st, fvc8::kDurationPart);
		CHECK(durStart == (1u + st.incrementCount) * fvc8::kMarkerSlotElems + st.noteCount);
		CHECK(fvc8::partData(payload, st, fvc8::kPositionPart) == payload + fvc8::kShardHeaderBytes);
		CHECK(fvc8::partData(payload, st, fvc8::kDurationPart)
			== payload + fvc8::kShardHeaderBytes + (size_t)durStart * 8u);
		CHECK(fvc8::getU64(fvc8::partData(payload, st, fvc8::kPositionPart)) == fvc8::kNotePosMarker);
		CHECK(fvc8::getU64(fvc8::partData(payload, st, fvc8::kDurationPart)) == fvc8::kNoteDurMarker);
		CHECK(fvc8::getU64(fvc8::partData(payload, st, fvc8::kPositionPart) + 8) == 0ull);
		CHECK(fvc8::getU64(fvc8::partData(payload, st, fvc8::kDurationPart) + 8) == 0ull);
		const uint8_t* durData = fvc8::partData(payload, st, fvc8::kDurationPart) + (size_t)fvc8::kMarkerSlotElems * 8u;
		for (uint32_t k = 0; k < st.noteCount; ++k) {
			if (fvc8::getF64(durData + (size_t)k * 8u) > 0.0) ++holds;
		}
		noteElems += fvc8::noteElemCount(st);
		partMarkers += 2u * fvc8::kMarkerSlotElems;
		markers += st.incrementCount;
		sumNotes += st.noteCount;
	}
	CHECK(sumNotes == notes.size());
	CHECK(holds == 900);
	CHECK(noteElems == notes.size() * 2ull);
	const uint64_t budget = (noteElems + partMarkers) * 8ull;
	CHECK(markers <= 150);
	CHECK(file.size() == budget + markers * (uint64_t)fvc8::kMarkerSlotElems * 8ull + fvc8::kHeaderBytes
		+ (uint64_t)sc * (fvc8::kDirEntryBytes + fvc8::kShardHeaderBytes));
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(notesEq(sortedByPos(decoded), notes));
	logFirstShards("9000-note multi-shard", file, 4);

	{
		std::vector<fvc8::Note> chordNotes;
		for (int i = 0; i < 8192; ++i) chordNotes.push_back(mk(0.001 * (i + 1), 0.0, (uint32_t)(i % 4), 0, 0));
		chordNotes[4096].pos = chordNotes[4095].pos;
		std::vector<uint8_t> cf;
		CHECK(fvc8::encodeFile(chordNotes, cf));
		uint32_t csc = 0;
		fvc8::U128 ctn;
		CHECK(fvc8::parseFile(cf.data(), cf.size(), csc, ctn));
		CHECK(csc == 2 && ctn == fvc8::U128((uint64_t)chordNotes.size()));
		fvc8::DirEntry c0, c1;
		CHECK(fvc8::dirEntryAt(cf.data(), cf.size(), 0, c0));
		CHECK(fvc8::dirEntryAt(cf.data(), cf.size(), 1, c1));
		CHECK(c0.noteCount == 4097 && c1.noteCount == 4095);
		std::vector<fvc8::Note> cout;
		CHECK(fvc8::decodeFile(cf.data(), cf.size(), cout));
		CHECK(notesEq(sortedByPos(cout), sortedByPos(chordNotes)));
	}
	{
		std::vector<fvc8::Note> samePos;
		for (size_t i = 0; i <= fvc8::kShardNoteBudget; ++i)
			samePos.push_back(mk(1.5, 0.0, (uint32_t)(i % 4), 0, (uint32_t)(i % 2)));
		std::vector<uint8_t> sf;
		CHECK(fvc8::encodeFile(samePos, sf));
		uint32_t ssc = 0;
		fvc8::U128 stn;
		CHECK(fvc8::parseFile(sf.data(), sf.size(), ssc, stn));
		CHECK(ssc == 1 && stn == fvc8::U128((uint64_t)samePos.size()));
		std::vector<fvc8::Note> sout;
		CHECK(fvc8::decodeFile(sf.data(), sf.size(), sout));
		CHECK(notesEq(sortedByPos(sout), sortedByPos(samePos)));
	}
}

static void testSpamTrackConstants() {
	CHECK(fvc8::kVersion == 11);
	CHECK(fvc8::kSpamTrackMarker == 0x7FF0000000000002ull);
	CHECK(fvc8::kSpamTrackMarker != fvc8::kNotePosMarker);
	CHECK(fvc8::kSpamTrackMarker != fvc8::kNoteDurMarker);
	CHECK(fvc8::kSpamTrackMarker != fvc8::kLaneIncrementMarker);
	CHECK(fvc8::kSpamTrackMarker != fvc8::kTypeIncrementMarker);
	CHECK(fvc8::kSpamTrackMarker != fvc8::kIndexIncrementMarker);
	CHECK((fvc8::kSpamTrackMarker & fvc8::kSignBit) == 0ull);
	CHECK(fvc8::kSpamTrackMarker >= 0x7FF0000000000000ull);
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kSpamTrackMarker)));
	CHECK(fvc8::kSpamTrackStructElems == 5u);
	CHECK(fvc8::kSpamShardBaseElems == 5u);
	CHECK(fvc8::kSpamTrackMinNotes == 8u);
	CHECK(fvc8::kSpamTrackMaxNotes32 == 0xFFFFFFFFu);
	CHECK(fvc8::kSpamTrackMaxStep == 0.25);
	CHECK(fvc8::kNoteSkipGapSec == 0.00005);
	CHECK(fvc8::kMaxExactIndex == 9007199254740992ull);
	CHECK(fvc8::kShardDurationSec == 1.0);
	const double s = std::ldexp(1.0, -16);
	for (uint64_t i = 0; i < 64; ++i)
		CHECK(fvc8::spamTrackPos(4.0, s, i) == 4.0 + (double)i * s);
	CHECK(fvc8::shardElemCount(0, 0) == 4ull);
	CHECK(fvc8::shardElemCount(0, 3) == 10ull);
	CHECK(fvc8::shardElemCount(5, 2) == 18ull);
	CHECK(fvc8::spamShardElemCount(1) == 10ull);
	CHECK(fvc8::spamShardElemCount(2) == 15ull);
	fvc8::ShardStats js;
	js.spamShard = true;
	js.noteCount = 100;
	js.elemCount = 10;
	js.incrementCount = 0;
	js.spamTrackCount = 1;
	js.spamTrackNotes = 100;
	CHECK(fvc8::partElemCount(js, fvc8::kPositionPart) == 10u);
	CHECK(fvc8::partElemCount(js, fvc8::kDurationPart) == 0u);
	CHECK(fvc8::partStartElem(js, fvc8::kPositionPart) == 0u);
	CHECK(fvc8::partStartElem(js, fvc8::kDurationPart) == 10u);
	fvc8::SpamTrack t;
	t.basePos = 4.0; t.step = s; t.dur = 0.25; t.count = 16; t.idx = 3; t.setKind(2, 1);
	CHECK(fvc8::spamTrackValid(t, true));
	CHECK(fvc8::spamTrackValid(t, false));
	{
		fvc8::SpamTrack badIdx = t;
		badIdx.idx = 0xFFFFFFFFu;
		CHECK(!fvc8::spamTrackValid(badIdx, true));
		CHECK(!fvc8::spamTrackValid(badIdx, false));
	}
	CHECK(fvc8::spamTrackLastPos(t) == fvc8::spamTrackPos(4.0, s, 15));
	CHECK(fvc8::spamTrackKindWord(t) == (((uint64_t)3 << 32) | ((2u << 8) | 1u)));
	fvc8::SpamTrack back;
	fvc8::spamTrackSetKindWord(back, fvc8::spamTrackKindWord(t));
	CHECK(back.idx == 3 && back.lane() == 1 && back.type() == 2);
}

static void testSpamTrackLayout() {
	const double step = std::ldexp(1.0, -16);
	fvc8::SpamTrack t;
	t.basePos = 4.0; t.step = step; t.dur = 0.25; t.count = 100; t.idx = 7; t.setKind(3, 2);
	std::vector<uint8_t> payload;
	fvc8::ShardStats st;
	CHECK(fvc8::encodeSpamShard(&t, 1, payload, &st));
	CHECK(payload.size() == fvc8::kShardHeaderBytes + 10u * 8u);
	CHECK(payload.size() == 120u);
	CHECK(st.spamShard && st.spamTrackCount == 1u && st.spamTrackNotes == 100u);
	CHECK(st.noteCount == 100u && st.elemCount == 10u && st.incrementCount == 0u);
	CHECK(st.laneRange == 3u && st.typeRange == 4u && st.indexRange == 8u);
	CHECK(st.firstPos == 4.0 && st.lastPos == fvc8::spamTrackPos(4.0, step, 99));
	CHECK(elemAt(payload, 0) == fvc8::kNotePosMarker);
	CHECK(elemAt(payload, 1) == 0ull);
	CHECK(elemAt(payload, 2) == fvc8::kSpamTrackMarker);
	CHECK(elemAt(payload, 3) == 0ull);
	CHECK(elemAt(payload, 4) == 1ull);
	CHECK(elemAt(payload, 5) == fvc8::dblBits(4.0));
	CHECK(elemAt(payload, 6) == fvc8::dblBits(step));
	CHECK(elemAt(payload, 7) == fvc8::dblBits(0.25));
	CHECK(elemAt(payload, 8) == 100ull);
	CHECK(elemAt(payload, 9) == fvc8::spamTrackKindWord(t));

	fvc8::ShardStats ps;
	CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), ps));
	CHECK(ps.spamShard && ps.spamTrackCount == 1u && ps.spamTrackNotes == 100u);
	CHECK(ps.elemCount == 10u && ps.incrementCount == 0u);
	CHECK(ps.firstPos == 4.0 && ps.lastPos == st.lastPos);

	std::vector<fvc8::Note> compactNotes;
	std::vector<fvc8::SpamTrack> compactTracks;
	fvc8::ShardStats cs;
	CHECK(fvc8::decodeShardCompact(payload.data(), payload.size(), compactNotes, compactTracks, &cs));
	CHECK(compactNotes.empty());
	CHECK(compactTracks.size() == 1u);
	CHECK(cs.spamShard && cs.spamTrackCount == 1u);
	if (compactTracks.size() == 1u) {
		const fvc8::SpamTrack& rt = compactTracks[0];
		CHECK(fvc8::dblBits(rt.basePos) == fvc8::dblBits(t.basePos));
		CHECK(fvc8::dblBits(rt.step) == fvc8::dblBits(t.step));
		CHECK(fvc8::dblBits(rt.dur) == fvc8::dblBits(t.dur));
		CHECK(rt.count == 100ull && rt.idx == 7u && rt.kindLo == t.kindLo);
	}

	std::vector<fvc8::Note> out;
	fvc8::ShardStats ds;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out, &ds));
	CHECK(ds.spamShard && ds.spamTrackCount == 1u && ds.spamTrackNotes == 100u);
	CHECK(out.size() == 100u);
	bool exact = out.size() == 100u;
	for (size_t i = 0; exact && i < out.size(); ++i) {
		const fvc8::Note& n = out[i];
		if (fvc8::dblBits(n.pos) != fvc8::dblBits(fvc8::spamTrackPos(4.0, step, (uint64_t)i))
				|| fvc8::dblBits(n.dur) != fvc8::dblBits(0.25)
				|| n.idx != 7u || n.kindLo != t.kindLo) exact = false;
	}
	CHECK(exact);

	// Two tracks share one marker array inside the same position part.
	fvc8::SpamTrack two[2];
	two[0] = t;
	two[1].basePos = 10.0; two[1].step = 2.0 * step; two[1].dur = 0.0;
	two[1].count = 50; two[1].idx = 2; two[1].setKind(0, 1);
	std::vector<uint8_t> multi;
	fvc8::ShardStats ms;
	CHECK(fvc8::encodeSpamShard(two, 2, multi, &ms));
	CHECK(multi.size() == fvc8::kShardHeaderBytes + 15u * 8u);
	CHECK(ms.spamShard && ms.spamTrackCount == 2u && ms.spamTrackNotes == 150u);
	CHECK(ms.noteCount == 150u && ms.elemCount == 15u);
	CHECK(ms.firstPos == 4.0 && ms.lastPos == fvc8::spamTrackLastPos(two[1]));
	std::vector<fvc8::Note> mn;
	std::vector<fvc8::SpamTrack> mt;
	CHECK(fvc8::decodeShardCompact(multi.data(), multi.size(), mn, mt));
	CHECK(mn.empty() && mt.size() == 2u);
	CHECK(mt.size() == 2u && mt[0].count == 100ull && mt[1].count == 50ull);
	std::vector<fvc8::Note> full;
	CHECK(fvc8::decodeShard(multi.data(), multi.size(), full));
	CHECK(full.size() == 150u);
	if (full.size() == 150u) {
		CHECK(noteEq(full[0], mk(4.0, 0.25, 7, 3, 2)));
		CHECK(noteEq(full[99], mk(fvc8::spamTrackPos(4.0, step, 99), 0.25, 7, 3, 2)));
		CHECK(noteEq(full[100], mk(10.0, 0.0, 2, 0, 1)));
		CHECK(noteEq(full[149], mk(fvc8::spamTrackPos(10.0, 2.0 * step, 49), 0.0, 2, 0, 1)));
	}

	// Encoder rejects invalid or overlapping descriptors.
	fvc8::SpamTrack badTrack = t;
	badTrack.count = 7;
	CHECK(!fvc8::spamTrackValid(badTrack, true));
	CHECK(fvc8::spamTrackValid(badTrack, false));
	std::vector<uint8_t> badOut;
	CHECK(!fvc8::encodeSpamShard(&badTrack, 1, badOut));
	badTrack = t;
	badTrack.step = fvc8::kSpamTrackMaxStep;
	CHECK(fvc8::spamTrackValid(badTrack, true));
	CHECK(fvc8::encodeSpamShard(&badTrack, 1, badOut));
	badTrack.step = fvc8::kSpamTrackMaxStep + 0.01;
	CHECK(!fvc8::spamTrackValid(badTrack, true));
	CHECK(!fvc8::encodeSpamShard(&badTrack, 1, badOut));
	fvc8::SpamTrack overlap[2] = { t, t };
	overlap[1].basePos = 4.0;
	CHECK(!fvc8::encodeSpamShard(overlap, 2, badOut));
	CHECK(!fvc8::encodeSpamShard(nullptr, 1, badOut));
	CHECK(!fvc8::encodeSpamShard(&t, 0, badOut));
}

static void testSpamTrackTenMillionMarker() {
	const uint64_t N = 10000000ull;
	const double step = std::ldexp(1.0, -16);
	fvc8::SpamTrack t;
	t.basePos = 12.0; t.step = step; t.dur = 0.5; t.count = N; t.idx = 3; t.setKind(1, 2);
	std::vector<fvc8::Note> regular;
	std::vector<fvc8::SpamTrack> tracks{ t };
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(regular, tracks, file));
	CHECK(file.size() == fvc8::kHeaderBytes + fvc8::kDirEntryBytes + 120u);
	CHECK(file.size() == 232u);

	uint32_t sc = 0;
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 1u);
	CHECK(tn == fvc8::U128(N));
	fvc8::DirEntry de;
	CHECK(fvc8::dirEntryAt(file.data(), file.size(), 0, de));
	CHECK(de.sec == 12);
	CHECK(de.noteCount == fvc8::U128(N));
	CHECK(de.payloadBytes == 120ull);
	CHECK(de.firstPos == 12.0 && de.lastPos == fvc8::spamTrackLastPos(t));

	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(file.data() + de.payloadOffset, (size_t)de.payloadBytes, st));
	CHECK(st.spamShard && st.spamTrackCount == 1u && st.spamTrackNotes == 10000000u);
	CHECK(st.noteCount == 10000000u && st.elemCount == 10u && st.incrementCount == 0u);
	const uint8_t* payload = file.data() + de.payloadOffset;
	CHECK(fvc8::getU64(payload + fvc8::kShardHeaderBytes + 2u * 8u) == fvc8::kSpamTrackMarker);
	CHECK(fvc8::getU64(payload + fvc8::kShardHeaderBytes + 4u * 8u) == 1ull);
	CHECK(fvc8::getU64(payload + fvc8::kShardHeaderBytes + 8u * 8u) == N);
	CHECK(fvc8::getU64(payload + fvc8::kShardHeaderBytes + 7u * 8u) == fvc8::dblBits(0.5));
	CHECK(fvc8::getU64(payload + fvc8::kShardHeaderBytes + 9u * 8u) == fvc8::spamTrackKindWord(t));
	// Only one spam track marker exists in the whole 10M-note chart.
	uint32_t markerCount = 0;
	for (uint32_t i = 0; i < st.elemCount; ++i)
		if (fvc8::getU64(payload + fvc8::kShardHeaderBytes + (size_t)i * 8u) == fvc8::kSpamTrackMarker) ++markerCount;
	CHECK(markerCount == 1u);

	std::vector<fvc8::Note> compactNotes;
	std::vector<fvc8::SpamTrack> compactTracks;
	CHECK(fvc8::decodeFileCompact(file.data(), file.size(), compactNotes, compactTracks));
	CHECK(compactNotes.empty());
	CHECK(compactTracks.size() == 1u);
	if (compactTracks.size() == 1u) {
		const fvc8::SpamTrack& rt = compactTracks[0];
		CHECK(rt.count == N);
		CHECK(fvc8::dblBits(rt.basePos) == fvc8::dblBits(12.0));
		CHECK(fvc8::dblBits(rt.step) == fvc8::dblBits(step));
		CHECK(fvc8::dblBits(rt.dur) == fvc8::dblBits(0.5));
		CHECK(rt.idx == 3u && rt.kindLo == t.kindLo);
		CHECK(fvc8::dblBits(fvc8::spamTrackPos(rt.basePos, rt.step, 0)) == fvc8::dblBits(12.0));
		CHECK(fvc8::dblBits(fvc8::spamTrackPos(rt.basePos, rt.step, 1)) == fvc8::dblBits(12.0 + step));
		CHECK(fvc8::dblBits(fvc8::spamTrackPos(rt.basePos, rt.step, N / 2)) == fvc8::dblBits(fvc8::spamTrackPos(12.0, step, N / 2)));
		CHECK(fvc8::dblBits(fvc8::spamTrackPos(rt.basePos, rt.step, N - 1)) == fvc8::dblBits(fvc8::spamTrackLastPos(t)));
	}

	// Counts above 32 bits are rejected without expansion.
	fvc8::SpamTrack tooBig = t;
	tooBig.count = 0x100000000ull;
	CHECK(!fvc8::spamTrackValid(tooBig, true));
	std::vector<uint8_t> bad;
	CHECK(!fvc8::encodeSpamShard(&tooBig, 1, bad));

	// A directory note count that disagrees with the track is rejected.
	std::vector<uint8_t> wrong = file;
	const uint64_t wrongCount = N - 1;
	std::memcpy(wrong.data() + fvc8::kHeaderBytes + 8u, &wrongCount, 8);
	std::vector<fvc8::Note> wn;
	std::vector<fvc8::SpamTrack> wt;
	CHECK(!fvc8::decodeFileCompact(wrong.data(), wrong.size(), wn, wt));
	CHECK(!fvc8::decodeFile(wrong.data(), wrong.size(), wn));

	// Two tracks can total more than 32 bits; compact decode keeps descriptors
	// only, while full expansion is refused above the 32-bit vector bound.
	{
		fvc8::SpamTrack a = t;
		a.basePos = 0.0; a.dur = 0.0; a.count = 0xFFFFFFFFull; a.idx = 1;
		fvc8::SpamTrack b = a;
		b.basePos = fvc8::spamTrackLastPos(a) + 1.0; b.idx = 2;
		std::vector<fvc8::Note> none;
		std::vector<fvc8::SpamTrack> bigTracks{ a, b };
		std::vector<uint8_t> bigFile;
		CHECK(fvc8::encodeFileWithTracks(none, bigTracks, bigFile));
		uint32_t bsc = 0;
		fvc8::U128 btn;
		CHECK(fvc8::parseFile(bigFile.data(), bigFile.size(), bsc, btn));
		CHECK(bsc == 2u);
		CHECK(btn == fvc8::U128(0x1FFFFFFFEull));
		std::vector<fvc8::Note> bn;
		std::vector<fvc8::SpamTrack> bt;
		CHECK(fvc8::decodeFileCompact(bigFile.data(), bigFile.size(), bn, bt));
		CHECK(bn.empty() && bt.size() == 2u);
		if (bt.size() == 2u) {
			CHECK(bt[0].count == 0xFFFFFFFFull && bt[1].count == 0xFFFFFFFFull);
			CHECK(bt[0].idx == 1u && bt[1].idx == 2u);
		}
		std::vector<fvc8::Note> full;
		CHECK(!fvc8::decodeFile(bigFile.data(), bigFile.size(), full));
	}

	// encodeFileWithTracks compresses a spam run still present in regular notes
	// (for example after an editor materialized a track).
	{
		std::vector<fvc8::Note> mat;
		for (int i = 0; i < 64; ++i)
			mat.push_back(mk(fvc8::spamTrackPos(6.0, step, (uint64_t)i), 0.125, 2, 1, 0));
		std::vector<uint8_t> f;
		CHECK(fvc8::encodeFileWithTracks(mat, std::vector<fvc8::SpamTrack>(), f));
		uint32_t msc = 0;
		fvc8::U128 mtn;
		CHECK(fvc8::parseFile(f.data(), f.size(), msc, mtn));
		CHECK(msc == 1u && mtn == fvc8::U128(64ull));
		fvc8::ShardStats mst;
		CHECK(fvc8::decodeShardCompact(f.data() + fvc8::kHeaderBytes + fvc8::kDirEntryBytes,
			f.size() - fvc8::kHeaderBytes - fvc8::kDirEntryBytes, wn, wt, &mst));
		CHECK(mst.spamShard && mst.spamTrackNotes == 64u);
		CHECK(wn.empty() && wt.size() == 1u);
		std::vector<fvc8::Note> mfull;
		CHECK(fvc8::decodeFile(f.data(), f.size(), mfull));
		CHECK(notesEq(mfull, mat));
	}
}

static void testSpamTrackExactnessFallback() {
	const double step = std::ldexp(1.0, -16);
	auto encodeHasTrack = [](const std::vector<fvc8::Note>& notes, bool expectTrack) {
		std::vector<uint8_t> f;
		CHECK(fvc8::encodeFile(notes, f));
		std::vector<fvc8::Note> rn;
		std::vector<fvc8::SpamTrack> tr;
		CHECK(fvc8::decodeFileCompact(f.data(), f.size(), rn, tr));
		if (expectTrack) CHECK(!tr.empty());
		else CHECK(tr.empty());
		std::vector<fvc8::Note> full;
		CHECK(fvc8::decodeFile(f.data(), f.size(), full));
		CHECK(notesEq(sortedByPos(full), sortedByPos(normalized(notes))));
	};
	auto dense = [&](int count, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
		std::vector<fvc8::Note> n;
		for (int i = 0; i < count; ++i)
			n.push_back(mk(fvc8::spamTrackPos(4.0, step, (uint64_t)i), dur, idx, type, lane));
		return n;
	};
	// Naive base + k*step does not round-trip bit-exactly here, so no track.
	{
		std::vector<fvc8::Note> n;
		for (int i = 0; i < 16; ++i) n.push_back(mk(60.0 + (double)i * 1e-5, 0.0, 0, 0, 0));
		encodeHasTrack(n, false);
	}
	// Step at or above the 0.05 ms skip gap is not compressed.
	{
		std::vector<fvc8::Note> n;
		const double slow = std::ldexp(1.0, -13);
		for (int i = 0; i < 16; ++i) n.push_back(mk(fvc8::spamTrackPos(4.0, slow, (uint64_t)i), 0.0, 0, 0, 0));
		encodeHasTrack(n, false);
		std::vector<fvc8::Note> edge;
		const double above = 0.00006; // comfortably above the 0.05 ms gap
		for (int i = 0; i < 16; ++i) edge.push_back(mk(fvc8::spamTrackPos(4.0, above, (uint64_t)i), 0.0, 0, 0, 0));
		encodeHasTrack(edge, false);
	}
	// Seven notes stay literal; eight notes compress.
	encodeHasTrack(dense(7, 0.0, 0, 0, 0), false);
	encodeHasTrack(dense(8, 0.0, 0, 0, 0), true);
	encodeHasTrack(dense(8, 0.5, 4, 2, 1), true);
	// A marker change in the middle breaks the run; both sides stay below eight.
	{
		std::vector<fvc8::Note> n = dense(12, 0.0, 0, 0, 0);
		for (int i = 5; i < 12; ++i) n[(size_t)i].idx = 1u;
		encodeHasTrack(n, false);
	}
	{
		std::vector<fvc8::Note> n = dense(16, 0.0, 0, 0, 0);
		for (int i = 8; i < 16; ++i) n[(size_t)i].setKind(0, 1);
		encodeHasTrack(n, true); // the first eight still form one track
	}
	// One position that is not bit-exact breaks the run.
	{
		std::vector<fvc8::Note> n = dense(8, 0.0, 0, 0, 0);
		n[7].pos = std::nextafter(n[7].pos, 5.0);
		encodeHasTrack(n, false);
	}
	// Equal positions cannot be a track.
	{
		std::vector<fvc8::Note> n;
		for (int i = 0; i < 10; ++i) n.push_back(mk(5.0, 0.0, 0, 0, 0));
		encodeHasTrack(n, false);
	}
	// Varying duration breaks the run into pieces shorter than eight.
	{
		std::vector<fvc8::Note> n = dense(12, 0.0, 0, 0, 0);
		n[5].dur = 0.25;
		encodeHasTrack(n, false);
	}
	{
		std::vector<fvc8::Note> n = dense(16, 0.0, 0, 0, 0);
		n[3].dur = 0.25;
		n[11].dur = 0.25;
		encodeHasTrack(n, false);
	}
}

static void testSpamTrackMixedAndChunking() {
	const double step = std::ldexp(1.0, -16);
	const size_t N = 200000;
	std::vector<fvc8::Note> notes;
	notes.reserve(N + 82);
	for (int i = 0; i < 40; ++i)
		notes.push_back(mk(3.0 + 0.02 * (double)i, (i % 5 == 0) ? 0.5 : 0.0,
			(uint32_t)(i % 4), (uint32_t)(i % 2), (uint32_t)(i % 3)));
	for (size_t i = 0; i < N; ++i)
		notes.push_back(mk(fvc8::spamTrackPos(4.0, step, (uint64_t)i), 0.25, 2, 1, 0));
	for (int i = 0; i < 42; ++i)
		notes.push_back(mk(9.0 + 0.02 * (double)i, 0.0,
			(uint32_t)(i % 4), 0, 1));
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(notes, file));
	uint32_t sc = 0;
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(tn == fvc8::U128((uint64_t)notes.size()));
	CHECK(sc == 3u);
	uint64_t regularCount = 0, spamShards = 0, trackCount = 0, trackNotes = 0;
	uint64_t dirNotes = 0;
	double prevLast = -1.0;
	bool havePrev = false;
	bool headersOk = true;
	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		fvc8::ShardStats st;
		CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, e));
		CHECK(fvc8::parseShardHeader(file.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
		CHECK(e.noteCount == fvc8::U128((uint64_t)st.noteCount));
		if (havePrev && e.firstPos < prevLast) headersOk = false;
		prevLast = e.lastPos;
		havePrev = true;
		dirNotes += e.noteCount.lo;
		if (st.spamShard) {
			++spamShards;
			trackCount += st.spamTrackCount;
			trackNotes += st.spamTrackNotes;
			if (e.lastPos <= e.firstPos) headersOk = false;
			if (fvc8::secondOf(st.firstPos) != fvc8::secondOf(st.lastPos)) {
				// One spam track spans several seconds without splitting.
				headersOk = headersOk && true;
			}
		} else {
			regularCount += st.noteCount;
		}
	}
	CHECK(headersOk);
	CHECK(dirNotes == (uint64_t)notes.size());
	CHECK(spamShards == 1u);
	CHECK(trackCount == 1u);
	CHECK(trackNotes == (uint64_t)N);
	CHECK(regularCount == 82u);
	fvc8::DirEntry spamEntry;
	CHECK(fvc8::dirEntryAt(file.data(), file.size(), 0, spamEntry));
	// The spam shard is stored whole even though it crosses seconds.
	CHECK(fvc8::secondOf(fvc8::spamTrackPos(4.0, step, 0)) == 4);
	CHECK(fvc8::secondOf(fvc8::spamTrackPos(4.0, step, N - 1)) > 4);

	std::vector<fvc8::Note> compactNotes;
	std::vector<fvc8::SpamTrack> compactTracks;
	CHECK(fvc8::decodeFileCompact(file.data(), file.size(), compactNotes, compactTracks));
	CHECK(compactNotes.size() == 82u);
	CHECK(compactTracks.size() == 1u);
	if (compactTracks.size() == 1u) CHECK(compactTracks[0].count == (uint64_t)N);

	std::vector<fvc8::Note> full;
	CHECK(fvc8::decodeFile(file.data(), file.size(), full));
	CHECK(notesEq(sortedByPos(full), sortedByPos(normalized(notes))));

	// Regular notes may sit exactly at the track start/end. Inside the span they
	// are allowed on another column and rejected on the track's own column.
	fvc8::SpamTrack t;
	t.basePos = 20.0; t.step = step; t.dur = 0.25; t.count = 64; t.idx = 1; t.setKind(2, 1);
	const double last = fvc8::spamTrackLastPos(t);
	std::vector<fvc8::Note> edgeNotes = {
		mk(19.5, 0.0, 9, 2, 2),
		mk(20.0, 0.1, 9, 2, 2),
		mk(last, 0.2, 5, 0, 0),
		mk(last + 0.5, 0.0, 5, 0, 0)
	};
	std::vector<uint8_t> edgeFile;
	CHECK(fvc8::encodeFileWithTracks(edgeNotes, std::vector<fvc8::SpamTrack>{ t }, edgeFile));
	std::vector<fvc8::Note> en;
	std::vector<fvc8::SpamTrack> et;
	CHECK(fvc8::decodeFileCompact(edgeFile.data(), edgeFile.size(), en, et));
	CHECK(en.size() == edgeNotes.size() && et.size() == 1u);
	std::vector<fvc8::Note> eFull;
	CHECK(fvc8::decodeFile(edgeFile.data(), edgeFile.size(), eFull));
	CHECK(eFull.size() == edgeNotes.size() + (size_t)t.count);
	uint64_t regularSeen = 0, trackSeen = 0;
	bool edgeOrderOk = true;
	for (size_t i = 0; i < eFull.size(); ++i) {
		const fvc8::Note& n = eFull[i];
		if (i > 0 && n.pos < eFull[i - 1].pos) edgeOrderOk = false;
		if (n.kindLo == ((2u << 8) | 2u) || n.idx == 5u) {
			++regularSeen;
			if (i == 0 && n.pos != 19.5) edgeOrderOk = false;
		} else if (n.idx == 1u && ((n.kindLo & 0xFFu) == 1u) && ((n.kindLo >> 8) == 2u)) {
			if (fvc8::dblBits(n.pos) != fvc8::dblBits(fvc8::spamTrackPos(20.0, step, trackSeen))) edgeOrderOk = false;
			++trackSeen;
		}
	}
	CHECK(edgeOrderOk);
	CHECK(trackSeen == t.count);
	CHECK(regularSeen == edgeNotes.size());
	// regular note at basePos comes before the track and the one at lastPos after it.
	std::vector<fvc8::Note> boundaryFull = eFull;
	CHECK(boundaryFull.size() == 4u + 64u);
	if (boundaryFull.size() == 68u) {
		CHECK(boundaryFull[0].pos == 19.5);
		CHECK(boundaryFull[1].pos == 20.0 && boundaryFull[1].idx == 9u);
		CHECK(boundaryFull[2].pos == 20.0 && boundaryFull[2].idx == 1u);
		CHECK(boundaryFull[65].idx == 1u);
		CHECK(boundaryFull[66].pos == last && boundaryFull[66].idx == 5u);
		CHECK(boundaryFull[67].pos == last + 0.5);
	}
	std::vector<uint8_t> interiorFile;
	std::vector<fvc8::Note> interior = { mk(fvc8::spamTrackPos(t.basePos, step, 5), 0.0, 0, 0, 0) };
	CHECK(fvc8::encodeFileWithTracks(interior, std::vector<fvc8::SpamTrack>{ t }, interiorFile));
	std::vector<fvc8::Note> inNotes;
	std::vector<fvc8::SpamTrack> inTracks;
	CHECK(fvc8::decodeFileCompact(interiorFile.data(), interiorFile.size(), inNotes, inTracks));
	CHECK(inNotes.size() == 1u && inTracks.size() == 1u);
	std::vector<fvc8::Note> sameCol = { mk(fvc8::spamTrackPos(t.basePos, step, 5), 0.0, t.idx, t.type(), t.lane()) };
	std::vector<uint8_t> sameColFile;
	CHECK(!fvc8::encodeFileWithTracks(sameCol, std::vector<fvc8::SpamTrack>{ t }, sameColFile));
}

static void testSpamTrackCorruption() {
	const double step = std::ldexp(1.0, -16);
	fvc8::SpamTrack t;
	t.basePos = 4.0; t.step = step; t.dur = 0.0; t.count = 100; t.idx = 7; t.setKind(3, 2);
	std::vector<uint8_t> p;
	fvc8::ShardStats good;
	CHECK(fvc8::encodeSpamShard(&t, 1, p, &good));
	CHECK(good.spamShard && good.spamTrackCount == 1u && good.spamTrackNotes == 100u);
	CHECK(good.elemCount == 10u && good.incrementCount == 0u);
	CHECK(good.laneRange == 3u && good.typeRange == 4u && good.indexRange == 8u);
	auto mutate = [&](uint32_t at, uint64_t v) {
		std::vector<uint8_t> b = p;
		std::memcpy(b.data() + fvc8::kShardHeaderBytes + (size_t)at * 8u, &v, 8);
		fvc8::ShardStats st;
		std::vector<fvc8::Note> cn, out;
		std::vector<fvc8::SpamTrack> ct;
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
		CHECK(!fvc8::decodeShardCompact(b.data(), b.size(), cn, ct));
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	};
	mutate(0, 0ull);
	mutate(0, fvc8::kNotePosMarker + 1ull);
	mutate(1, 1ull);
	mutate(2, fvc8::kSpamTrackMarker + 1ull);
	mutate(2, 0ull);
	mutate(2, fvc8::kNoteDurMarker);
	mutate(3, 1ull);
	mutate(4, 0ull);
	mutate(4, 2ull);
	mutate(4, 0xFFFFFFFFull);
	mutate(5, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	mutate(5, fvc8::dblBits(std::numeric_limits<double>::infinity()));
	mutate(5, fvc8::dblBits(-4.0));
	mutate(5, fvc8::kSignBit); // -0.0
	mutate(5, fvc8::dblBits(1.0e300));
	mutate(5, fvc8::dblBits(5.0)); // disagrees with header firstPos
	mutate(6, 0ull);
	mutate(6, fvc8::dblBits(-step));
	mutate(6, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	mutate(6, fvc8::dblBits(std::numeric_limits<double>::infinity()));
	mutate(6, fvc8::dblBits(fvc8::kSpamTrackMaxStep));
	mutate(6, fvc8::dblBits(0.001));
	mutate(6, fvc8::dblBits(std::ldexp(1.0, -100)));
	mutate(7, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	mutate(7, fvc8::dblBits(std::numeric_limits<double>::infinity()));
	mutate(7, fvc8::dblBits(-1.0));
	mutate(7, fvc8::kSignBit); // -0.0
	mutate(8, 0ull);
	mutate(8, 1ull);
	mutate(8, 99ull);
	mutate(8, 101ull);
	mutate(8, 0xFFFFFFFFull);
	mutate(8, 0xFFFFFFFFFFFFFFFFull);
	mutate(9, fvc8::spamTrackKindWord(t) ^ (1ull << 32)); // idx 6 -> wrong index range
	mutate(9, (fvc8::spamTrackKindWord(t) & 0xFFFFFFFF00000000ull) | ((3u << 8) | 9u)); // wrong lane range
	mutate(9, (fvc8::spamTrackKindWord(t) & 0xFFFFFFFF00000000ull) | ((7u << 8) | 2u)); // wrong type range
	{
		std::vector<uint8_t> b = p;
		b.pop_back();
		fvc8::ShardStats st;
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		b.resize(b.size() + 8u, 0u);
		fvc8::ShardStats st;
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		// Header first/last must match the track and be ordered.
		std::vector<uint8_t> b = p;
		const double wrong = 4.5;
		std::memcpy(b.data() + 24, &wrong, 8);
		fvc8::ShardStats st;
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		double last = fvc8::spamTrackLastPos(t);
		std::memcpy(b.data() + 32, &last, 8);
		const uint32_t inc = 1u;
		std::memcpy(b.data() + 20, &inc, 4);
		fvc8::ShardStats st;
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		// Tiny shard with a huge declared note count is rejected before expansion.
		const uint64_t P = fvc8::kNotePosMarker;
		const uint64_t J = fvc8::kSpamTrackMarker;
		std::vector<uint64_t> elems = { P, 0ull, J, 0ull, 1ull,
			fvc8::dblBits(4.0), fvc8::dblBits(step), 0ull, 16ull, fvc8::spamTrackKindWord(t) };
		const std::vector<uint8_t> bad = buildShard(elems, 0xFFFFFFFFu, 3, 4, 8, 0, 4.0, fvc8::spamTrackLastPos(t));
		fvc8::ShardStats st;
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::parseShardHeader(bad.data(), bad.size(), st));
		CHECK(!fvc8::decodeShard(bad.data(), bad.size(), out));
	}
	{
		// Handcrafted shard with two overlapping tracks is rejected at parse time.
		const uint64_t P = fvc8::kNotePosMarker;
		const uint64_t J = fvc8::kSpamTrackMarker;
		std::vector<uint64_t> elems = { P, 0ull, J, 0ull, 2ull,
			fvc8::dblBits(4.0), fvc8::dblBits(step), 0ull, 100ull, fvc8::spamTrackKindWord(t),
			fvc8::dblBits(fvc8::spamTrackPos(4.0, step, 50)), fvc8::dblBits(step), 0ull, 100ull, fvc8::spamTrackKindWord(t) };
		const std::vector<uint8_t> bad = buildShard(elems, 200, 3, 4, 8, 0, 4.0, fvc8::spamTrackLastPos(t));
		fvc8::ShardStats st;
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::parseShardHeader(bad.data(), bad.size(), st));
		CHECK(!fvc8::decodeShard(bad.data(), bad.size(), out));
	}
	{
		// Track marker without the array length word.
		const uint64_t P = fvc8::kNotePosMarker;
		const uint64_t J = fvc8::kSpamTrackMarker;
		std::vector<uint64_t> elems = { P, 0ull, J, 0ull };
		const std::vector<uint8_t> bad = buildShard(elems, 0, 1, 1, 1, 0, 4.0, 4.0);
		fvc8::ShardStats st;
		CHECK(!fvc8::parseShardHeader(bad.data(), bad.size(), st));
	}
	{
		// Container checks: directory note count, sec, firstPos, ordering, totals.
		fvc8::SpamTrack tr;
		tr.basePos = 20.0; tr.step = step; tr.dur = 0.25; tr.count = 500; tr.idx = 1; tr.setKind(2, 1);
		std::vector<fvc8::Note> regular = { mk(19.0, 0.0, 0, 0, 0), mk(25.0, 0.0, 0, 0, 0) };
		std::vector<uint8_t> file;
		CHECK(fvc8::encodeFileWithTracks(regular, std::vector<fvc8::SpamTrack>{ tr }, file));
		uint32_t sc = 0;
		fvc8::U128 tn;
		CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
		CHECK(sc == 3u);
		CHECK(tn == fvc8::U128(502ull));
		auto rejectFile = [&](std::vector<uint8_t> b) {
			std::vector<fvc8::Note> rn, full;
			std::vector<fvc8::SpamTrack> tracks;
			CHECK(!fvc8::decodeFileCompact(b.data(), b.size(), rn, tracks));
			CHECK(!fvc8::decodeFile(b.data(), b.size(), full));
		};
		{
			std::vector<uint8_t> b = file;
			uint64_t badNoteCount = 501ull;
			std::memcpy(b.data() + fvc8::kHeaderBytes + 1u * fvc8::kDirEntryBytes + 8u, &badNoteCount, 8);
			rejectFile(b);
		}
		{
			std::vector<uint8_t> b = file;
			const int64_t badSec = 21;
			std::memcpy(b.data() + fvc8::kHeaderBytes + 1u * fvc8::kDirEntryBytes, &badSec, 8);
			rejectFile(b);
		}
		{
			std::vector<uint8_t> b = file;
			const double badFirst = 20.5;
			std::memcpy(b.data() + fvc8::kHeaderBytes + 1u * fvc8::kDirEntryBytes + 40u, &badFirst, 8);
			rejectFile(b);
		}
		{
			std::vector<uint8_t> b = file;
			const uint64_t badTotal = 503ull;
			std::memcpy(b.data() + 24, &badTotal, 8);
			rejectFile(b);
		}
		{
			// Build a valid file whose shards are ordered wrongly: regular at 30s
			// before a track at 20s.
			std::vector<uint8_t> regPayload;
			fvc8::ShardStats regStats;
			fvc8::Note later = mk(30.0, 0.0, 0, 0, 0);
			CHECK(fvc8::encodeShard(&later, 1, regPayload, &regStats));
			std::vector<uint8_t> spamPayload;
			fvc8::ShardStats spamStats;
			CHECK(fvc8::encodeSpamShard(&tr, 1, spamPayload, &spamStats));
			const std::vector<uint8_t> bad = assembleContainer(
				{ regPayload, spamPayload },
				{ regStats, spamStats },
				{ 30, 20 });
			rejectFile(bad);
		}
		{
			// Regular shard after a spam track that starts inside the track span
			// on another column is valid.
			std::vector<uint8_t> regPayload;
			fvc8::ShardStats regStats;
			fvc8::Note inside = mk(20.0 + 10.0 * step, 0.0, 0, 0, 0);
			CHECK(fvc8::encodeShard(&inside, 1, regPayload, &regStats));
			std::vector<uint8_t> spamPayload;
			fvc8::ShardStats spamStats;
			CHECK(fvc8::encodeSpamShard(&tr, 1, spamPayload, &spamStats));
			const std::vector<uint8_t> ok = assembleContainer(
				{ spamPayload, regPayload },
				{ spamStats, regStats },
				{ 20, 20 });
			std::vector<fvc8::Note> rn, full;
			std::vector<fvc8::SpamTrack> tracks;
			CHECK(fvc8::decodeFileCompact(ok.data(), ok.size(), rn, tracks));
			CHECK(rn.size() == 1u && tracks.size() == 1u);
			CHECK(fvc8::decodeFile(ok.data(), ok.size(), full));
			CHECK(full.size() == 501u);
		}
		{
			// A regular note on the marker's own column inside the span is
			// rejected by the encoder.
			std::vector<fvc8::Note> sameCol = { mk(20.0 + 10.0 * step, 0.0, tr.idx, tr.type(), tr.lane()) };
			std::vector<uint8_t> badEnc;
			CHECK(!fvc8::encodeFileWithTracks(sameCol, std::vector<fvc8::SpamTrack>{ tr }, badEnc));
		}
		{
			// Same-column interior overlap built by hand is rejected by both
			// decoders too.
			std::vector<uint8_t> regPayload;
			fvc8::ShardStats regStats;
			fvc8::Note badInside = mk(20.0 + 10.0 * step, 0.0, tr.idx, tr.type(), tr.lane());
			CHECK(fvc8::encodeShard(&badInside, 1, regPayload, &regStats));
			std::vector<uint8_t> spamPayload;
			fvc8::ShardStats spamStats;
			CHECK(fvc8::encodeSpamShard(&tr, 1, spamPayload, &spamStats));
			const std::vector<uint8_t> bad = assembleContainer(
				{ spamPayload, regPayload },
				{ spamStats, regStats },
				{ 20, 20 });
			rejectFile(bad);
		}
	}
}

int main() {
	testIncrementMarkerIds();
	testNotePacking();
	testMarkerCostParity();
	testLiteralInterleavedShape();
	testMarkerSweep();
	testRoundTrip();
	testRangeWrapAndDurationPart();
	testRangesFromActualValues();
	testCorruptionRejected();
	testFileContainer();
	testMultiShardContainer();
	testOrderPaths();
	testOrderOptimality();
	testFuzzRoundTrip();
	testSizeReasonable();
	testShardBudgetChunking();
	testSpamTrackConstants();
	testSpamTrackLayout();
	testSpamTrackTenMillionMarker();
	testSpamTrackExactnessFallback();
	testSpamTrackMixedAndChunking();
	testSpamTrackCorruption();
	std::printf("test_chart_format: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
