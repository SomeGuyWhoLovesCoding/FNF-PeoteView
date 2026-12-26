// FVC8 chart format tests — the uncompressed 64-bit-float interleaved codec
// in include/chart_format.h.
//
// These tests cover:
//   * the note element itself: [float64 position (sign bit = duration
//     follows)][float64 duration] — pure float64s; 8 bytes (64 bits) for a
//     note without a duration, 16 bytes (128 bits) with a duration;
//   * the shard's literal interleaved stream: increment markers inline before
//     the note element they belong to, the literal shape the format spec gives;
//   * the three increment marker values [INF][INF] / [INF][0] / [0][INF] and
//     the incremental note loop (temporary lane/type/index start at zero and
//     increment on every marker hit, wrapping at the shard's actual range);
//   * the increment-marker counting rule: markers are counted lanes times,
//     types times and indexes times per shard, so the encoder sweeps the
//     counters through the ranges and the marker count follows the ranges,
//     not the note count;
//   * the byte budget: note elements cost exactly 8.000 bytes per note and
//     16.000 bytes with a duration; file shards hold up to ~4,096 notes so
//     the per-shard markers/header are tiny on top of that;
//   * the FVC8 file container, corruption rejection and round-trip fuzzing.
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
	n.pos = pos; n.dur = dur; n.idx = idx; n.type = type; n.lane = lane;
	return n;
}
static bool noteEq(const fvc8::Note& a, const fvc8::Note& b) {
	return a.pos == b.pos && a.dur == b.dur && a.idx == b.idx && a.type == b.type && a.lane == b.lane;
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
		n.lane &= fvc8::kMaxLane;
		n.type &= fvc8::kMaxType;
	}
	return notes;
}
static uint64_t elemAt(const std::vector<uint8_t>& payload, size_t i) {
	return fvc8::getU64(payload.data() + fvc8::kShardHeaderBytes + i * 8u);
}
// Byte-buffer builder for hand-made shard payloads.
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
// Counts the marker elements of a payload by value (tests only use normal
// positions/durations, so a raw element compare is exact).
struct MarkerTally { uint32_t lane = 0, type = 0, index = 0, notes = 0, holds = 0; };
static MarkerTally tallyMarkers(const std::vector<uint8_t>& payload) {
	fvc8::ShardStats st;
	MarkerTally t;
	if (!fvc8::parseShardHeader(payload.data(), payload.size(), st)) return t;
	for (uint32_t i = 0; i < st.elemCount; ++i) {
		const uint64_t b = elemAt(payload, i);
		if (b == fvc8::kLaneIncrementMarker) { ++t.lane; continue; }
		if (b == fvc8::kTypeIncrementMarker) { ++t.type; continue; }
		if (b == fvc8::kIndexIncrementMarker) { ++t.index; continue; }
		if ((b & fvc8::kPosSignBit) != 0ull) { ++t.holds; ++i; }
		++t.notes;
	}
	return t;
}

static void testIncrementMarkerIds() {
	// [INF][INF] -> high 32 bits 0x7FF00000 ("INF"), low 32 bits 0x7FF00000.
	CHECK(fvc8::kLaneIncrementMarker == 0x7FF000007FF00000ull);
	CHECK((fvc8::kLaneIncrementMarker >> 32) == 0x7FF00000ull);
	CHECK((fvc8::kLaneIncrementMarker & 0xFFFFFFFFull) == 0x7FF00000ull);
	// [INF][0] -> +INF.
	CHECK(fvc8::kTypeIncrementMarker == 0x7FF0000000000000ull);
	CHECK((fvc8::kTypeIncrementMarker >> 32) == 0x7FF00000ull);
	CHECK((fvc8::kTypeIncrementMarker & 0xFFFFFFFFull) == 0u);
	// [0][INF] -> high 32 bits zero, low 32 bits INF.
	CHECK(fvc8::kIndexIncrementMarker == 0x000000007FF00000ull);
	CHECK((fvc8::kIndexIncrementMarker >> 32) == 0u);
	CHECK((fvc8::kIndexIncrementMarker & 0xFFFFFFFFull) == 0x7FF00000ull);
	// The three markers are distinct and have their sign bit clear.
	CHECK(fvc8::kLaneIncrementMarker != fvc8::kTypeIncrementMarker);
	CHECK(fvc8::kLaneIncrementMarker != fvc8::kIndexIncrementMarker);
	CHECK(fvc8::kTypeIncrementMarker != fvc8::kIndexIncrementMarker);
	CHECK((fvc8::kLaneIncrementMarker & fvc8::kPosSignBit) == 0ull);
	CHECK((fvc8::kTypeIncrementMarker & fvc8::kPosSignBit) == 0ull);
	CHECK((fvc8::kIndexIncrementMarker & fvc8::kPosSignBit) == 0ull);
	// None of the markers is a valid position (the lane/type markers are not
	// finite; the index marker is a subnormal no real chart position equals).
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kLaneIncrementMarker)));
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kTypeIncrementMarker)));
	CHECK(fvc8::bitsDbl(fvc8::kIndexIncrementMarker) != 0.0);
	CHECK(fvc8::bitsDbl(fvc8::kIndexIncrementMarker) > 0.0);
}

// The literal interleaved shard shape requested for the format:
//   [INF][INF][INF][0][0][INF][position][position][position][position]
//   [duration][0][INF][position][position][0][INF][position][duration]
//   [position][INF][INF][INF][0][0][INF][position][position][0][INF]
// The literal example stops at that last index marker; the shard's index-0
// note follows it. The marker tally is exactly lanes + types + indexes
// (2 + 2 + 5 = 9) — markers counted per lane, per type and per index value,
// not per note (there are 11 notes).
static void testLiteralInterleavedShape() {
	const uint64_t L = fvc8::kLaneIncrementMarker;
	const uint64_t T = fvc8::kTypeIncrementMarker;
	const uint64_t I = fvc8::kIndexIncrementMarker;
	const uint64_t pos13 = fvc8::dblBits(1.3) | fvc8::kPosSignBit;
	const uint64_t pos16 = fvc8::dblBits(1.6) | fvc8::kPosSignBit;
	const std::vector<uint64_t> elems = {
		L, T, I,                                     // lane 0->1, type 0->1, index 0->1
		fvc8::dblBits(1.0), fvc8::dblBits(1.1), fvc8::dblBits(1.2),
		pos13, fvc8::dblBits(0.25),                 // 4th note is a hold
		I,                                           // index 1->2
		fvc8::dblBits(1.4), fvc8::dblBits(1.5),
		I,                                           // index 2->3
		pos16, fvc8::dblBits(0.5),                  // hold
		fvc8::dblBits(1.7),
		L, T, I,                                     // lane 1->0, type 1->0, index 3->4
		fvc8::dblBits(1.8), fvc8::dblBits(1.9),
		I,                                           // index 4->0 (the 21st token of the example)
		fvc8::dblBits(1.95)                         // the index-0 note that marker sets up
	};
	CHECK(elems.size() == 22);
	const std::vector<uint8_t> payload = buildShard(elems, 11, 2, 2, 5, 9, 1.0, 1.95);
	std::vector<fvc8::Note> out;
	fvc8::ShardStats st;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out, &st));
	CHECK(st.noteCount == 11);
	CHECK(st.laneRange == 2 && st.typeRange == 2 && st.indexRange == 5);
	CHECK(st.incrementCount == 9);
	CHECK(st.incrementCount == st.laneRange + st.typeRange + st.indexRange);
	CHECK(st.elemCount == 22);
	CHECK(fvc8::noteElemCount(st) == 13); // 11 positions + 2 durations
	CHECK(st.firstPos == 1.0 && st.lastPos == 1.95);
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
			if (out[(size_t)i].idx != expIdx[i] || out[(size_t)i].type != expType[i] || out[(size_t)i].lane != expLane[i]) fieldsOk = false;
		CHECK(fieldsOk);
		CHECK(out[3].dur == 0.25 && out[6].dur == 0.5);
		bool othersPlain = true;
		for (int i = 0; i < 11; ++i)
			if (i != 3 && i != 6 && out[(size_t)i].dur != 0.0) othersPlain = false;
		CHECK(othersPlain);
		CHECK(out[10].pos == 1.95);
	}

	// Encoding the same notes spends no more markers than the literal shape
	// (9 = lanes + types + indexes) and still round-trips to the same chart
	// once the loader's stable position sort runs.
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
	CHECK(fvc8::noteElemCount(es) == 13);
	CHECK(es.elemCount == es.incrementCount + 13);
	CHECK(enc.size() == fvc8::kShardHeaderBytes + (size_t)es.elemCount * 8u);
	CHECK(es.firstPos == 1.0 && es.lastPos == 1.95);
	std::vector<fvc8::Note> back;
	CHECK(fvc8::decodeShard(enc.data(), enc.size(), back));
	CHECK(notesEq(sortedByPos(back), notes));
}

static void testMarkerSweep() {
	// (a) A single lane/type over indexes 0..8: however the positions are
	// ordered, the encoder sweeps the index counter 0 -> 8 and spends
	// indexRange - 1 = 8 index markers, zero lane markers, zero type markers.
	const std::vector<fvc8::Note> idxSweep = [&] {
		std::vector<fvc8::Note> v;
		for (int i = 0; i < 9; ++i)
			v.push_back(mk(0.0625 * (9 - i), 0.0, (uint32_t)i, 0, 0)); // idx i at pos 0.5625, 0.5, ...
		return v;
	}();
	std::vector<uint8_t> p;
	CHECK(fvc8::encodeShard(idxSweep.data(), idxSweep.size(), p));
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(p.data(), p.size(), st));
	CHECK(st.laneRange == 1 && st.typeRange == 1 && st.indexRange == 9);
	CHECK(st.incrementCount == 8); // == indexRange - 1 (<= indexes times)
	CHECK(st.elemCount == 17);     // 8 markers + 9 positions
	CHECK(st.firstPos == 0.0625 && st.lastPos == 0.5625);
	const MarkerTally tIdx = tallyMarkers(p);
	CHECK(tIdx.lane == 0 && tIdx.type == 0 && tIdx.index == 8 && tIdx.notes == 9 && tIdx.holds == 0);
	// The stream is in increment-sweep order (idx 0..8), not position order.
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeShard(p.data(), p.size(), out));
	CHECK(out.size() == 9);
	if (out.size() == 9) {
		bool sweepOk = true;
		for (int i = 0; i < 9; ++i)
			if (out[(size_t)i].idx != (uint32_t)i || out[(size_t)i].pos != 0.0625 * (9 - i)) sweepOk = false;
		CHECK(sweepOk);
		// First note is idx 0 (no marker), then one marker before each next note.
		CHECK(elemAt(p, 0) == fvc8::dblBits(0.5625));
		CHECK(elemAt(p, 1) == fvc8::kIndexIncrementMarker);
		CHECK(elemAt(p, 2) == fvc8::dblBits(0.5));
		CHECK(elemAt(p, 3) == fvc8::kIndexIncrementMarker);
		CHECK(elemAt(p, 16) == fvc8::dblBits(0.0625));
	}
	CHECK(notesEq(sortedByPos(out), sortedByPos(idxSweep)));

	// (b) A lane sweep: four lanes at scrambled positions -> 3 lane markers.
	std::vector<fvc8::Note> laneSweep = {
		mk(0.3, 0.0, 0, 0, 3), mk(0.1, 0.0, 0, 0, 1), mk(0.4, 0.0, 0, 0, 0), mk(0.2, 0.0, 0, 0, 2)
	};
	std::vector<uint8_t> pl;
	CHECK(fvc8::encodeShard(laneSweep.data(), laneSweep.size(), pl));
	fvc8::ShardStats ls;
	CHECK(fvc8::parseShardHeader(pl.data(), pl.size(), ls));
	CHECK(ls.laneRange == 4 && ls.typeRange == 1 && ls.indexRange == 1);
	CHECK(ls.incrementCount == 3);
	CHECK(ls.firstPos == 0.1 && ls.lastPos == 0.4);
	const MarkerTally tLane = tallyMarkers(pl);
	CHECK(tLane.lane == 3 && tLane.type == 0 && tLane.index == 0);
	std::vector<fvc8::Note> lout;
	CHECK(fvc8::decodeShard(pl.data(), pl.size(), lout));
	CHECK(notesEq(sortedByPos(lout), sortedByPos(laneSweep)));

	// (c) Blocks that sweep all three counters: lane0/type0/index0 then
	// lane1/type1/indexes 1..8. The minimum is exactly
	// (laneRange-1) + (typeRange-1) + (indexRange-1) = 1 + 1 + 8 = 10
	// markers for 19 notes, even though the notes are stored scrambled.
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
	CHECK(bs.elemCount == 29);
	CHECK(notesEq(sortedByPos([&] {
		std::vector<fvc8::Note> o;
		fvc8::decodeShard(pb.data(), pb.size(), o);
		return o;
	}()), blocks));

	// (d) Chords keep their input relative order across the exact-DP path.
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
	CHECK(st.laneRange == 2);      // lanes 0..1 -> range 2
	CHECK(st.typeRange == 3);      // types 0..2 -> range 3
	CHECK(st.indexRange == 4);     // indices 0..3 -> range 4
	CHECK(st.firstPos == 0.125);
	CHECK(st.lastPos == 0.95);
	// 9 notes, 3 of them with a duration -> 9 positions + 3 durations = 12
	// float64s of note elements; everything else is an increment marker.
	CHECK(fvc8::noteElemCount(st) == 12);
	CHECK(st.elemCount == st.incrementCount + 12);
	CHECK(payload.size() == fvc8::kShardHeaderBytes + (size_t)st.elemCount * 8u);
	// The sweep ordering beats the naive position-order marker count.
	const uint64_t naive = fvc8::markerCost(sortedByPos(notes), st.laneRange, st.typeRange, st.indexRange);
	CHECK(naive == 19);
	CHECK(st.incrementCount < naive);
	CHECK(st.incrementCount <= st.laneRange + st.typeRange + st.indexRange + 8);
	const MarkerTally tally = tallyMarkers(payload);
	CHECK(tally.lane + tally.type + tally.index == st.incrementCount);
	CHECK(tally.notes == 9 && tally.holds == 3);

	// Deterministic encoder.
	std::vector<uint8_t> again;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), again));
	CHECK(again == payload);

	std::vector<fvc8::Note> decoded;
	fvc8::ShardStats st2;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), decoded, &st2));
	CHECK(decoded.size() == notes.size());
	CHECK(st2.elemCount == st.elemCount && st2.incrementCount == st.incrementCount);
	// The stream may be in sweep order; the stable position sort restores the
	// input order, including the chords' input order.
	CHECK(notesEq(sortedByPos(decoded), notes));
	CHECK(notesEq(sortedByPos(decoded), sortedByPos(notes)));

	// File container round-trip on the same notes.
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(notes, file));
	std::vector<fvc8::Note> fout;
	CHECK(fvc8::decodeFile(file.data(), file.size(), fout));
	CHECK(notesEq(sortedByPos(fout), sortedByPos(notes)));

	// Explicit interleaved stream layout for a tiny shard:
	//   n1 = (pos 1.0, lane 0, type 0, idx 0)  -> just the position
	//   n2 = (pos 1.5, lane 1, type 0, idx 2)  -> lane marker, 2 index markers, position
	std::vector<fvc8::Note> tiny = { mk(1.0, 0.0, 0, 0, 0), mk(1.5, 0.0, 2, 0, 1) };
	std::vector<uint8_t> tinyPayload;
	CHECK(fvc8::encodeShard(tiny.data(), tiny.size(), tinyPayload));
	fvc8::ShardStats ts;
	CHECK(fvc8::parseShardHeader(tinyPayload.data(), tinyPayload.size(), ts));
	CHECK(ts.laneRange == 2);
	CHECK(ts.typeRange == 1);
	CHECK(ts.indexRange == 3);
	CHECK(ts.elemCount == 5);
	CHECK(ts.incrementCount == 3);           // lane marker + two index markers
	CHECK(fvc8::noteElemCount(ts) == 2);     // two note positions, no durations
	CHECK(elemAt(tinyPayload, 0) == fvc8::dblBits(1.0));           // first note has no increments
	CHECK(elemAt(tinyPayload, 1) == fvc8::kLaneIncrementMarker);  // 0 -> 1
	CHECK(elemAt(tinyPayload, 2) == fvc8::kIndexIncrementMarker); // 0 -> 1
	CHECK(elemAt(tinyPayload, 3) == fvc8::kIndexIncrementMarker); // 1 -> 2
	CHECK(elemAt(tinyPayload, 4) == fvc8::dblBits(1.5));          // position
	std::vector<fvc8::Note> tinyOut;
	CHECK(fvc8::decodeShard(tinyPayload.data(), tinyPayload.size(), tinyOut));
	CHECK(tinyOut.size() == 2);
	CHECK(noteEq(tinyOut[0], tiny[0]));
	CHECK(noteEq(tinyOut[1], tiny[1]));
}

static void testRangeWrapAndSignBit() {
	// Indexes 3, 0, 2 with range 4. The sweep order is 0 -> 2 -> 3:
	// note idx 0 costs nothing, idx 2 costs 2 markers, idx 3 costs 1 more
	// (the modular increment 2 -> 3), 3 markers total for 3 notes.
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
	CHECK(st.elemCount == 6);
	// Stream: [pos 0.2 idx0][I][I][pos 0.3 idx2][I][pos 0.1 idx3].
	CHECK(elemAt(payload, 0) == fvc8::dblBits(0.2));
	CHECK(elemAt(payload, 1) == fvc8::kIndexIncrementMarker);
	CHECK(elemAt(payload, 2) == fvc8::kIndexIncrementMarker);
	CHECK(elemAt(payload, 3) == fvc8::dblBits(0.3));
	CHECK(elemAt(payload, 4) == fvc8::kIndexIncrementMarker);
	CHECK(elemAt(payload, 5) == fvc8::dblBits(0.1));
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out));
	CHECK(out.size() == 3);
	CHECK(out[0].idx == 0 && out[1].idx == 2 && out[2].idx == 3);
	CHECK(out[0].lane == 0 && out[1].lane == 0 && out[2].lane == 0);
	CHECK(out[0].type == 0 && out[1].type == 0 && out[2].type == 0);
	CHECK(notesEq(sortedByPos(out), notes));

	// Wrap: a full cycle back to 0. Indexes 0..3 with range 4: 0 -> 1 -> 2 ->
	// 3 -> 0 spends 1 hit per step (4 markers = indexRange), and the last
	// note wraps 3 -> 0 with ONE hit.
	std::vector<fvc8::Note> cyc = {
		mk(0.01, 0.0, 0, 0, 0), mk(0.02, 0.0, 3, 0, 0), mk(0.03, 0.0, 1, 0, 0), mk(0.04, 0.0, 2, 0, 0)
	};
	std::vector<uint8_t> cp;
	CHECK(fvc8::encodeShard(cyc.data(), cyc.size(), cp));
	fvc8::ShardStats cs;
	CHECK(fvc8::parseShardHeader(cp.data(), cp.size(), cs));
	CHECK(cs.indexRange == 4);
	CHECK(cs.incrementCount == 3); // sweep 0,1,2,3: 3 hits, no wrap needed
	std::vector<fvc8::Note> cout;
	CHECK(fvc8::decodeShard(cp.data(), cp.size(), cout));
	CHECK(notesEq(sortedByPos(cout), cyc));
	// Hand-built wrap check: markers 3->0 on range 4 is a single hit.
	{
		const uint64_t I = fvc8::kIndexIncrementMarker;
		const std::vector<uint64_t> wrapElems = {
			I, I, I, fvc8::dblBits(0.1), I, I, fvc8::dblBits(0.2)
		};
		std::vector<uint8_t> wp = buildShard(wrapElems, 2, 1, 1, 4, 5, 0.1, 0.2);
		std::vector<fvc8::Note> wout;
		CHECK(fvc8::decodeShard(wp.data(), wp.size(), wout));
		CHECK(wout.size() == 2);
		CHECK(wout[0].idx == 3 && wout[1].idx == 1); // 0->3, then 3->0->1
	}

	// Sign bit of a position = "a duration element follows". The note
	// element itself is 8 bytes without a duration, 16 bytes with one.
	std::vector<fvc8::Note> holds = {
		mk(1.25, 0.0, 0, 0, 0),     // 8-byte note element
		mk(1.3, 0.75, 0, 0, 0)      // 16-byte note element
	};
	std::vector<uint8_t> hp;
	CHECK(fvc8::encodeShard(holds.data(), holds.size(), hp));
	fvc8::ShardStats hs;
	CHECK(fvc8::parseShardHeader(hp.data(), hp.size(), hs));
	CHECK(hs.elemCount == 3); // pos + pos + dur
	CHECK(hs.incrementCount == 0);
	CHECK(fvc8::noteElemCount(hs) == 3);
	CHECK(hp.size() == fvc8::kShardHeaderBytes + 3 * 8);
	const uint64_t plainBits = elemAt(hp, 0);
	const uint64_t holdPosBits = elemAt(hp, 1);
	const uint64_t holdDurBits = elemAt(hp, 2);
	CHECK((plainBits & fvc8::kPosSignBit) == 0ull);
	CHECK(fvc8::bitsDbl(plainBits) == 1.25);
	CHECK((holdPosBits & fvc8::kPosSignBit) != 0ull);           // sign bit = has duration
	CHECK(fvc8::bitsDbl(holdPosBits & ~fvc8::kPosSignBit) == 1.3); // position is positive
	CHECK(fvc8::bitsDbl(holdDurBits) == 0.75);
	CHECK((holdDurBits & fvc8::kPosSignBit) == 0ull);
	std::vector<fvc8::Note> hout;
	CHECK(fvc8::decodeShard(hp.data(), hp.size(), hout));
	CHECK(hout.size() == 2);
	CHECK(hout[0].dur == 0.0 && hout[1].dur == 0.75);
	CHECK(hout[1].pos == 1.3);
}

static void testRangesFromActualValues() {
	// Fields whose only value is 0 have range 1: no marker is ever emitted
	// for them, so a plain single-lane/single-type/single-index chart costs
	// exactly 8 bytes per note element (no duration -> no extra float64).
	std::vector<fvc8::Note> flat;
	for (int i = 0; i < 100; ++i) flat.push_back(mk(0.001 * i, 0.0, 0, 0, 0));
	std::vector<uint8_t> fp;
	CHECK(fvc8::encodeShard(flat.data(), flat.size(), fp));
	fvc8::ShardStats fs;
	CHECK(fvc8::parseShardHeader(fp.data(), fp.size(), fs));
	CHECK(fs.laneRange == 1 && fs.typeRange == 1 && fs.indexRange == 1);
	CHECK(fs.incrementCount == 0);
	CHECK(fs.elemCount == 100);
	CHECK(fp.size() == fvc8::kShardHeaderBytes + 100 * 8); // 8.000 bytes/note
	std::vector<fvc8::Note> fout;
	CHECK(fvc8::decodeShard(fp.data(), fp.size(), fout));
	CHECK(notesEq(fout, flat)); // position order already costs zero markers

	// A note with a duration costs 16 bytes of note element.
	std::vector<fvc8::Note> oneHold = { mk(1.0, 0.5, 0, 0, 0) };
	std::vector<uint8_t> oneHoldBytes;
	CHECK(fvc8::encodeShard(oneHold.data(), oneHold.size(), oneHoldBytes));
	CHECK(oneHoldBytes.size() == fvc8::kShardHeaderBytes + 16);

	// A sparse high value still counts from 0 up to the actual maximum:
	// index 5 with range 6 needs 5 index markers on its first appearance.
	std::vector<fvc8::Note> sparse = { mk(1.0, 0.0, 5, 0, 0) };
	std::vector<uint8_t> sp;
	CHECK(fvc8::encodeShard(sparse.data(), sparse.size(), sp));
	fvc8::ShardStats ss;
	CHECK(fvc8::parseShardHeader(sp.data(), sp.size(), ss));
	CHECK(ss.indexRange == 6);
	CHECK(ss.incrementCount == 5);
	CHECK(ss.elemCount == 5 + 1);
	for (int i = 0; i < 5; ++i) CHECK(elemAt(sp, (size_t)i) == fvc8::kIndexIncrementMarker);
	CHECK(elemAt(sp, 5) == fvc8::dblBits(1.0));

	// Positions <= 0 / NaN clamp to 0; durations <= 0 / NaN become 0; the
	// high bits of type/lane are masked to their chart fields.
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
	CHECK(cst.incrementCount == 5 + 255); // type 0->5 and lane 0->255
	std::vector<fvc8::Note> cout;
	CHECK(fvc8::decodeShard(cp.data(), cp.size(), cout));
	CHECK(cout.size() == 3);
	CHECK(cout[0].pos == 0.0 && cout[0].dur == 0.0);
	CHECK(cout[1].pos == 0.0 && cout[1].dur == 0.0);
	CHECK(cout[2].pos == 0.25 && cout[2].dur == 0.0);
	CHECK(cout[2].type == 5u);
	CHECK(cout[2].lane == 0xFFu);

	// Absurd field values (billions of unary increments) are rejected by
	// the per-shard safety bound instead of exhausting memory; index
	// 0xFFFFFFFF (not expressible as a 32-bit range max+1) is rejected too.
	{
		std::vector<fvc8::Note> huge = { mk(1.0, 0.0, 0xFFFFFFFEu, 0, 0) };
		std::vector<uint8_t> hp;
		CHECK(!fvc8::encodeShard(huge.data(), huge.size(), hp));
		std::vector<fvc8::Note> maxIdx = { mk(1.0, 0.0, 0xFFFFFFFFu, 0, 0) };
		CHECK(!fvc8::encodeShard(maxIdx.data(), maxIdx.size(), hp));
		// A position whose 64-bit pattern equals the index increment marker
		// would be read back as a marker, not a position: rejected on encode.
		const double markerPosVal = fvc8::bitsDbl(fvc8::kIndexIncrementMarker);
		CHECK(markerPosVal > 0.0); // otherwise normPos would clamp it to 0
		std::vector<fvc8::Note> idPos = { mk(markerPosVal, 0.0, 0, 0, 0) };
		CHECK(!fvc8::encodeShard(idPos.data(), idPos.size(), hp));
		idPos[0] = mk(markerPosVal, 0.25, 0, 0, 0);
		std::vector<uint8_t> idPosBytes;
		CHECK(!fvc8::encodeFile(idPos, idPosBytes));
	}

	// Empty shard.
	std::vector<uint8_t> empty;
	CHECK(fvc8::encodeShard(nullptr, 0, empty));
	CHECK(empty.size() == fvc8::kShardHeaderBytes);
	std::vector<fvc8::Note> eout;
	fvc8::ShardStats es;
	CHECK(fvc8::decodeShard(empty.data(), empty.size(), eout, &es));
	CHECK(eout.empty());
	CHECK(es.noteCount == 0 && es.elemCount == 0 && es.incrementCount == 0);
	CHECK(es.laneRange == 1 && es.typeRange == 1 && es.indexRange == 1);
	CHECK(es.firstPos == 0.0 && es.lastPos == 0.0);
}

static void testCorruptionRejected() {
	const uint64_t L = fvc8::kLaneIncrementMarker;
	const uint64_t T = fvc8::kTypeIncrementMarker;
	const uint64_t I = fvc8::kIndexIncrementMarker;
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
	CHECK(good.incrementCount == 3); // 0->1 on lane/type/index for the second note
	CHECK(good.elemCount == 6);      // 3 markers + 2 positions + 1 duration

	// Truncated payload / header.
	CHECK(!fvc8::decodeShard(p.data(), p.size() - 1, out));
	CHECK(!fvc8::decodeShard(p.data(), 16, out));
	CHECK(!fvc8::parseShardHeader(p.data(), p.size() - 1, st));

	// Corrupted header fields.
	auto corruptU32 = [&](size_t at, uint32_t value) {
		std::vector<uint8_t> b = p;
		fvc8::writeU32At(b, at, value);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	};
	corruptU32(8, 0);                 // laneRange = 0
	corruptU32(12, 0);                // typeRange = 0
	corruptU32(16, 0);                // indexRange = 0
	corruptU32(8, 257);               // laneRange above the 8-bit lane field
	corruptU32(12, 0x1000001u);       // typeRange above the 24-bit type field
	corruptU32(20, 2);                // incrementCount disagrees with markers present
	corruptU32(20, 5);                // incrementCount too high
	corruptU32(0, good.elemCount + 1); // elemCount does not match bytes
	corruptU32(4, good.noteCount + 1); // noteCount too big (more notes claimed than present)
	corruptU32(4, 0);                  // noteCount 0 with elements present
	corruptU32(4, 1);                  // noteCount 1: too few notes for the elements
	{
		// noteCount too small: a 3rd note was actually encoded.
		std::vector<uint8_t> b = p;
		fvc8::writeU32At(b, 4, good.noteCount - 1);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// firstPos / lastPos must be the shard's minimum / maximum.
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
	{
		// Swapped stats: firstPos > lastPos.
		std::vector<uint8_t> b = buildShard({ fvc8::dblBits(2.0), fvc8::dblBits(1.0) }, 2, 1, 1, 1, 0, 2.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}

	// Hand-built minimal shards: 40-byte header, all ranges 1, no markers.
	auto minimal = [](uint32_t noteCount, const std::vector<uint64_t>& elems, double firstPos, double lastPos) {
		return buildShard(elems, noteCount, 1, 1, 1, 0, firstPos, lastPos);
	};
	// A position with the duration sign bit but no duration element after it.
	{
		std::vector<uint8_t> b = minimal(1, { fvc8::dblBits(1.0) | fvc8::kPosSignBit }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// A duration float64 whose own sign bit is set (negative) is rejected.
	{
		std::vector<uint8_t> b = minimal(1, { fvc8::dblBits(1.0) | fvc8::kPosSignBit, fvc8::dblBits(-0.5) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// A zero duration is rejected (a sign-bit position must carry a > 0 duration).
	{
		std::vector<uint8_t> b = minimal(1, { fvc8::dblBits(1.0) | fvc8::kPosSignBit, fvc8::dblBits(0.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// NaN / infinite durations are rejected.
	{
		std::vector<uint8_t> b = minimal(1, { fvc8::dblBits(1.0) | fvc8::kPosSignBit,
			fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// A negative position is not a valid position element.
	{
		std::vector<uint8_t> b = minimal(1, { fvc8::dblBits(-1.0) }, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// A non-finite non-marker float64 is rejected as a position.
	{
		std::vector<uint8_t> b = minimal(1, { 0x7FF0000000000001ull }, 1.0, 1.0); // NaN, not a marker
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// An ID-only tail with no note must not satisfy noteCount.
	{
		std::vector<uint8_t> b = buildShard({ L }, 1, 2, 1, 1, 1, 0.0, 0.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// Elements with noteCount 0 (a marker-only shard) are rejected.
	{
		std::vector<uint8_t> b = buildShard({ L }, 0, 2, 1, 1, 1, 0.0, 0.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// An empty shard must have the zeroed stats.
	{
		std::vector<uint8_t> b = buildShard({}, 0, 1, 1, 1, 0, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// A note element count above 2 per note (more positions than notes can hold):
	// 3 elements, 1 note, 0 markers.
	{
		std::vector<uint8_t> b = minimal(1, { fvc8::dblBits(1.0), fvc8::dblBits(1.1), fvc8::dblBits(1.2) }, 1.0, 1.2);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}

	// Out-of-order positions inside one shard ARE valid (the encoder stores
	// increment-sweep order); the header stats are the min / max.
	{
		std::vector<uint8_t> b = minimal(2, { fvc8::dblBits(0.9), fvc8::dblBits(0.1) }, 0.1, 0.9);
		CHECK(fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(out.size() == 2);
		CHECK(out[0].pos == 0.9 && out[1].pos == 0.1);
	}
	// A shard may span several seconds (file shards group many notes, not
	// one second's worth).
	{
		std::vector<uint8_t> b = minimal(2, { fvc8::dblBits(1.0), fvc8::dblBits(2.0) }, 1.0, 2.0);
		CHECK(fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(out.size() == 2 && out[0].pos == 1.0 && out[1].pos == 2.0);
	}
	// A single note with wrong stats is rejected.
	{
		std::vector<uint8_t> b = minimal(1, { fvc8::dblBits(1.0) }, 1.0, 1.5);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// Marker counting: lane/type/index increments wrap at the shard range, so
	// extra markers of a range-1 field have no effect and stay counted.
	{
		// One note, index 1, range 2: marker I sets idx 1; a trailing T marker
		// has no effect (typeRange 1) but counts as a marker element.
		std::vector<uint8_t> b = buildShard({ I, fvc8::dblBits(1.0), T }, 1, 1, 1, 2, 2, 1.0, 1.0);
		CHECK(fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(out.size() == 1 && out[0].idx == 1 && out[0].type == 0);
		std::vector<uint8_t> bad = buildShard({ I, fvc8::dblBits(1.0), T }, 1, 1, 1, 2, 1, 1.0, 1.0);
		CHECK(!fvc8::decodeShard(bad.data(), bad.size(), out)); // incrementCount says 1, stream has 2
	}
}

static void testFileContainer() {
	std::vector<fvc8::Note> notes = {
		mk(2.25, 0.0, 0, 0, 0),   // out of order on purpose
		mk(0.125, 0.0, 0, 0, 0),
		mk(1.5, 0.5, 2, 1, 1),
		mk(0.75, 0.0, 1, 0, 0),
		mk(0.5, 0.0, 3, 0, 0)
	};
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(notes, file));
	CHECK(file.size() >= fvc8::kHeaderBytes);
	CHECK(std::memcmp(file.data(), "FVC8", 4) == 0);
	// No compression: the file must not carry a zstd frame magic.
	const uint8_t zstdMagic[4] = { 0x28, 0xB5, 0x2F, 0xFD };
	CHECK(std::search(file.begin(), file.end(), zstdMagic, zstdMagic + 4) == file.end());
	// Version 3 is written (note-budget shards in increment-sweep order) and
	// is the only accepted version: older versions (1, 2) are rejected, and
	// so is any unknown version.
	CHECK((uint16_t)(file[4] | ((uint16_t)file[5] << 8)) == fvc8::kVersion);
	CHECK(fvc8::kVersion == 3);
	for (uint16_t badVersion : { (uint16_t)0, (uint16_t)1, (uint16_t)2, (uint16_t)4 }) {
		std::vector<uint8_t> bad = file;
		bad[4] = (uint8_t)(badVersion & 0xFFu);
		bad[5] = (uint8_t)(badVersion >> 8);
		std::vector<fvc8::Note> badOut;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), badOut));
	}

	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	CHECK(fvc8::parseFile(file.data(), file.size(), shardCount, totalNotes));
	CHECK(shardCount == 1);   // 5 notes fit in one shard (spans seconds 0..2)
	CHECK(totalNotes == 5);
	CHECK(fvc8::getU64(file.data() + 32) == fvc8::kHeaderBytes + shardCount * fvc8::kDirEntryBytes);

	fvc8::DirEntry e0;
	CHECK(fvc8::dirEntryAt(file.data(), file.size(), 0, e0));
	CHECK(e0.sec == 0 && e0.noteCount == 5 && e0.firstPos == 0.125 && e0.lastPos == 2.25);
	CHECK(e0.payloadOffset == fvc8::kHeaderBytes + fvc8::kDirEntryBytes);
	CHECK(e0.payloadOffset + e0.payloadBytes == file.size());

	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(decoded.size() == 5);
	CHECK(notesEq(sortedByPos(decoded), sortedByPos(notes)));
	// Note elements are exactly the budget: 8 bytes per note, 16 with a hold.
	{
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(file.data() + e0.payloadOffset, (size_t)e0.payloadBytes, st));
		uint64_t holds = 0;
		for (const fvc8::Note& n : notes) if (n.dur > 0.0) ++holds;
		CHECK(holds == 1);
		CHECK(fvc8::noteElemCount(st) == st.noteCount + holds);
		CHECK((uint64_t)fvc8::noteElemCount(st) * 8ull == (uint64_t)notes.size() * 8ull + holds * 8ull);
	}
	// The directory sec is the second of the shard's first (minimum) position.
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

	// Encoding the same notes from a shuffled input order is byte-identical
	// when all positions are distinct (position order is canonical after sort).
	{
		std::vector<fvc8::Note> shuffled = { notes[1], notes[4], notes[3], notes[2], notes[0] };
		std::vector<uint8_t> file2;
		CHECK(fvc8::encodeFile(shuffled, file2));
		CHECK(file2 == file);
	}
	// Duplicate positions keep their input order (chords are never reordered).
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
		CHECK(!notesEq(sortedByPos(oa), sortedByPos(ob))); // chord order is part of the note order
	}

	// Empty chart file.
	std::vector<fvc8::Note> none;
	std::vector<uint8_t> emptyFile;
	CHECK(fvc8::encodeFile(none, emptyFile));
	CHECK(emptyFile.size() == fvc8::kHeaderBytes);
	CHECK(fvc8::parseFile(emptyFile.data(), emptyFile.size(), shardCount, totalNotes));
	CHECK(shardCount == 0 && totalNotes == 0);
	std::vector<fvc8::Note> noneOut;
	CHECK(fvc8::decodeFile(emptyFile.data(), emptyFile.size(), noneOut));
	CHECK(noneOut.empty());

	// Corrupted container rejected.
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
		fvc8::writeU32At(bad, 12, 99); // shardCount lies
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		bad[4] = 9; // version
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		bad[8] = 1; // flags must be 0
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		fvc8::writeU32At(bad, 16, 40); // dirEntryBytes
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		bad[20] = 1; // reserved must be 0
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		// A corrupt header claiming billions of notes is rejected by the
		// directory count check before any large reserve happens.
		const uint64_t huge = 0xFFFFFFFFull;
		std::memcpy(bad.data() + 24, &huge, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t weird = fvc8::getU64(bad.data() + 32) + 8; // dataOffset lies
		std::memcpy(bad.data() + 32, &weird, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	// Directory entry corruptions (entry 0 starts at byte 48).
	{
		std::vector<uint8_t> bad = file;
		const double wrongFirst = 0.5; // not the shard's min position
		std::memcpy(bad.data() + 48 + 32, &wrongFirst, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const double wrongLast = 0.6;
		std::memcpy(bad.data() + 48 + 40, &wrongLast, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t wrongSec = 1; // shard 0 is second 0
		std::memcpy(bad.data() + 48, &wrongSec, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t wrongCount = 4; // shard 0 holds 5 notes
		std::memcpy(bad.data() + 48 + 8, &wrongCount, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t wrongBytes = fvc8::getU64(bad.data() + 48 + 24) - 8;
		std::memcpy(bad.data() + 48 + 24, &wrongBytes, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t wrongOff = fvc8::getU64(bad.data() + 48 + 16) + 8;
		std::memcpy(bad.data() + 48 + 16, &wrongOff, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t wrongTotal = e0.noteCount - 1; // totalNotes lies (4 != 5)
		std::memcpy(bad.data() + 24, &wrongTotal, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t huge = 0xFFFFFFFFFFFFFFFFull; // payload offset way out
		std::memcpy(bad.data() + 48 + 16, &huge, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
}

// ---------------------------------------------------------------------------
// Increment-sweep ordering paths: exact note DP (n <= 13), exact run DP
// (runs <= 12), and the sorted/greedy heuristic (runs > 12). Every path must
// keep chord order, beat (or tie) the position-order marker count and round
// trip through decodeShard + the loader's stable position sort.
// ---------------------------------------------------------------------------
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
	CHECK(st.elemCount == st.incrementCount + (uint32_t)notes.size() + holds);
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
	// Path 1: exact note DP (n = 11 <= 13) with a 3-note chord.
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

	// Path 2: exact run DP (n = 14 > 13, 8 runs <= 12) with 3 chords.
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

	// Path 3: heuristic (n = 20 > 13, 15 runs > 12): sorted candidates +
	// greedy nearest sweep.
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
		// At least one of the sweep paths must beat the position-order cost.
		CHECK(st.incrementCount < fvc8::markerCost(p3, st.laneRange, st.typeRange, st.indexRange));
	}

	// Path 4: heuristic with many runs (sorted candidates + work-capped note
	// greedy).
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

	// Path 5: many runs with high-cardinality fields (2,000 distinct
	// indexes): the note greedy hits its work cap and is discarded, the
	// sorted-run candidates are kept. Encoding stays fast and round-trips.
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
		CHECK(fvc8::noteElemCount(st) == p5.size() + 40);
	}
}

// Brute-force reference: fewest markers over every order of `notes` (runs are
// the equal-position groups; a valid order keeps each run's input order).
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

	// Exact note DP (n <= 13) equals the brute-force optimum over every note
	// order that keeps chord order (chords may be split, never reordered).
	int noteCases = 0, noteWins = 0;
	for (int iter = 0; iter < 30; ++iter) {
		const uint32_t n = 4u + (nextRng() % 5u); // 4..8 notes, 8! = 40320 orders
		std::vector<fvc8::Note> notes;
		for (uint32_t i = 0; i < n; ++i) {
			const uint32_t slot = nextRng() % 3u;
			notes.push_back(mk(0.1 + 0.1 * slot, 0.0, nextRng() % 5u, nextRng() % 2u, nextRng() % 3u));
		}
		const std::vector<fvc8::Note> posOrder = sortedByPos(notes);
		uint32_t lr = 1, tr = 1, ir = 1;
		for (const fvc8::Note& q : posOrder) {
			lr = std::max(lr, q.lane + 1u);
			tr = std::max(tr, q.type + 1u);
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
	CHECK(noteWins >= 15); // the DP really beats position order, not just ties

	// Exact run DP (n > 13, runs <= 12) equals the brute-force optimum over
	// every run order.
	int runCases = 0, runWins = 0;
	for (int iter = 0; iter < 16; ++iter) {
		const uint32_t runs = 5u + (nextRng() % 2u); // 5 or 6 runs, <= 720 orders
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
			lr = std::max(lr, q.lane + 1u);
			tr = std::max(tr, q.type + 1u);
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

	// Zero base cost: every note has the same single lane/type/index, so the
	// ranges are all 1 and no marker can ever be spent (early return path).
	{
		std::vector<fvc8::Note> flat;
		for (int i = 0; i < 20; ++i) flat.push_back(mk(0.02 * (i + 1), 0.0, 0, 0, 0));
		std::vector<uint8_t> payload;
		CHECK(fvc8::encodeShard(flat.data(), flat.size(), payload));
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
		CHECK(st.laneRange == 1 && st.typeRange == 1 && st.indexRange == 1);
		CHECK(st.incrementCount == 0);
		CHECK(st.elemCount == 20);
	}

	// Large shard, exactly 12 position runs (run-DP path): 2,400 notes in 12
	// runs. Run-to-run costs are precomputed, so this is instant.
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
	uint64_t totalNotes = 0, totalMarkers = 0, totalNaive = 0, totalHolds = 0, totalNoteElems = 0;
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
			if (prevPos >= 0.0 && (r % 9u) == 0u) pos = prevPos; // chord at the previous position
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

		// Re-encoding the decoded notes must preserve the chart too.
		std::vector<uint8_t> file2;
		std::vector<fvc8::Note> decoded2;
		if (!fvc8::encodeFile(decoded, file2) || !fvc8::decodeFile(file2.data(), file2.size(), decoded2)
				|| !notesEq(sortedByPos(decoded2), expect)) {
			CHECK(!"fuzz re-encode mismatch");
			allOk = false;
			break;
		}
		++gChecks;

		// Per-shard accounting, range, stats and marker vs naive checks.
		uint32_t shardCount = 0;
		uint64_t total = 0;
		if (!fvc8::parseFile(file.data(), file.size(), shardCount, total) || total != expect.size()) {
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
			uint32_t maxLane = 0, maxType = 0, maxIdx = 0, holds = 0;
			for (const fvc8::Note& x : shardSorted) {
				maxLane = std::max(maxLane, x.lane);
				maxType = std::max(maxType, x.type);
				maxIdx = std::max(maxIdx, x.idx);
				if (x.dur > 0.0) ++holds;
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
			if (st.elemCount != st.incrementCount + st.noteCount + holds) {
				CHECK(!"fuzz element accounting mismatch");
				allOk = false;
			}
			if ((uint64_t)(st.elemCount - st.incrementCount) * 8ull != (uint64_t)st.noteCount * 8ull + (uint64_t)holds * 8ull) {
				CHECK(!"fuzz note element budget mismatch");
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
			totalHolds += holds;
			totalNoteElems += st.elemCount - st.incrementCount;
		}
		if (!allOk) break;
	}
	CHECK(allOk);
	CHECK(totalNotes > 1000);
	CHECK(totalNoteElems == totalNotes + totalHolds);
	CHECK(totalMarkers < totalNaive); // the sweep ordering always pays off overall
	std::printf("  [fuzz] 30 random charts: %llu notes, %llu markers (position order: %llu)\n",
		(unsigned long long)totalNotes, (unsigned long long)totalMarkers, (unsigned long long)totalNaive);
}

// Logs the first few file shards against their note count: notes, holds,
// note elements (x8 bytes), markers, payload bytes, bytes per note.
static void logFirstShards(const char* label, const std::vector<uint8_t>& file, uint32_t limit) {
	uint32_t sc = 0;
	uint64_t tn = 0;
	if (!fvc8::parseFile(file.data(), file.size(), sc, tn)) return;
	std::printf("  [shards] %s: %u shard(s), %llu notes, %llu bytes (%.3f bytes/note)\n",
		label, sc, (unsigned long long)tn, (unsigned long long)file.size(),
		tn ? (double)file.size() / (double)tn : 0.0);
	std::printf("  [shards] idx notes holds noteElems markers payload noteBytes payload/note\n");
	for (uint32_t s = 0; s < sc && s < limit; ++s) {
		fvc8::DirEntry e;
		fvc8::ShardStats st;
		if (!fvc8::dirEntryAt(file.data(), file.size(), s, e)) return;
		if (!fvc8::parseShardHeader(file.data() + e.payloadOffset, (size_t)e.payloadBytes, st)) return;
		const uint32_t holds = fvc8::noteElemCount(st) - st.noteCount;
		std::printf("  [shards] %3u %5u %5u %9u %7u %7llu %9llu %12.3f\n", s, st.noteCount, holds,
			fvc8::noteElemCount(st), st.incrementCount, (unsigned long long)e.payloadBytes,
			(unsigned long long)fvc8::noteElemCount(st) * 8ull,
			(double)e.payloadBytes / (double)st.noteCount);
	}
}

static void testSizeReasonable() {
	// A typical 4-key pattern over 125 quarter-second windows: alternating
	// lanes 0/1, type 0, indices 0..3 and every 16th note a short hold. The
	// uncompressed FVC8 stream must stay close to the 8-byte note element.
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
		uint64_t tn = 0;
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
	const uint64_t budget4k = (uint64_t)notes.size() * 8ull + 125ull * 8ull;
	const uint64_t headers4k = fvc8::kHeaderBytes + fvc8::kDirEntryBytes + fvc8::kShardHeaderBytes;
	std::printf("  [size] 2000-note 4K chart: %llu bytes (%.3f bytes/note), note elements %llu B (8.000/plain + 16.000/hold = %llu B), %llu markers (position order: %llu)\n",
		(unsigned long long)file.size(), (double)file.size() / (double)notes.size(),
		(unsigned long long)budget4k, (unsigned long long)budget4k,
		(unsigned long long)markers, (unsigned long long)naive);
	logFirstShards("2000-note 4K", file, 4);
	CHECK(markers < naive);
	CHECK(markers <= 8); // near the 4-marker sweep minimum for these ranges
	CHECK(file.size() == budget4k + markers * 8ull + headers4k);
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(decoded.size() == notes.size());
	CHECK(notesEq(sortedByPos(decoded), notes));

	// A 9-key-style chart: lanes 0..8, type 0, indices 0..8, 4000 notes over
	// ~28 seconds (36 notes per quarter second). Markers stay per-shard
	// ranges, so the file stays near the 8-byte note element even with 9 keys.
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
		uint64_t tn = 0;
		CHECK(fvc8::parseFile(nineFile.data(), nineFile.size(), sc, tn));
		CHECK(tn == nine.size());
		for (uint32_t s = 0; s < sc; ++s) {
			fvc8::DirEntry e;
			CHECK(fvc8::dirEntryAt(nineFile.data(), nineFile.size(), s, e));
			std::vector<fvc8::Note> sn;
			fvc8::ShardStats st;
			CHECK(fvc8::decodeShard(nineFile.data() + e.payloadOffset, (size_t)e.payloadBytes, sn, &st));
			nineMarkers += st.incrementCount;
			nineNaive += fvc8::markerCost(sortedByPos(sn), st.laneRange, st.typeRange, st.indexRange);
			// Per-shard rule: lanes + types + indexes per shard is the ceiling
			// this pattern reaches (a complete lane/index sweep each shard).
			CHECK(st.incrementCount <= st.laneRange + st.typeRange + st.indexRange);
		}
	}
	const uint64_t budget9k = (uint64_t)nine.size() * 8ull + 200ull * 8ull;
	const uint64_t headers9k = fvc8::kHeaderBytes + fvc8::kDirEntryBytes + fvc8::kShardHeaderBytes;
	std::printf("  [size] 4000-note 9-key chart: %llu bytes (%.3f bytes/note), note elements %llu B (8.000/plain + 16.000/hold = %llu B), %llu markers (position order: %llu)\n",
		(unsigned long long)nineFile.size(), (double)nineFile.size() / (double)nine.size(),
		(unsigned long long)budget9k, (unsigned long long)budget9k,
		(unsigned long long)nineMarkers, (unsigned long long)nineNaive);
	logFirstShards("4000-note 9-key", nineFile, 4);
	CHECK(nineMarkers < nineNaive);
	CHECK(nineMarkers <= 24); // near the 16-marker sweep minimum for these ranges
	CHECK(nineFile.size() == budget9k + nineMarkers * 8ull + headers9k);
	std::vector<fvc8::Note> nineDecoded;
	CHECK(fvc8::decodeFile(nineFile.data(), nineFile.size(), nineDecoded));
	CHECK(notesEq(sortedByPos(nineDecoded), nine));
}

// Multi-shard containers: builds a real 3-shard container by hand and checks
// multi-shard decode, multi-shard corruption and rejection of old versions.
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
	}
	const uint64_t dataOffset = fvc8::kHeaderBytes + 3ull * fvc8::kDirEntryBytes;
	uint64_t totalBytes = dataOffset;
	uint64_t totalNotes = 0;
	for (size_t g = 0; g < 3; ++g) {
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
	fvc8::putU32(file, 3u);
	fvc8::putU32(file, fvc8::kDirEntryBytes);
	fvc8::putU32(file, 0u);
	fvc8::putU64(file, totalNotes);
	fvc8::putU64(file, dataOffset);
	fvc8::putU64(file, totalBytes);
	uint64_t off = dataOffset;
	for (size_t g = 0; g < 3; ++g) {
		fvc8::putU64(file, (uint64_t)secs[g]);
		fvc8::putU64(file, stats[g].noteCount);
		fvc8::putU64(file, off);
		fvc8::putU64(file, payloads[g].size());
		fvc8::putF64(file, stats[g].firstPos);
		fvc8::putF64(file, stats[g].lastPos);
		off += payloads[g].size();
	}
	for (size_t g = 0; g < 3; ++g) file.insert(file.end(), payloads[g].begin(), payloads[g].end());
	std::vector<fvc8::Note> expected = s0;
	expected.insert(expected.end(), s1.begin(), s1.end());
	expected.insert(expected.end(), s2.begin(), s2.end());
	{
		std::vector<fvc8::Note> out;
		CHECK(fvc8::decodeFile(file.data(), file.size(), out));
		CHECK(notesEq(sortedByPos(out), sortedByPos(expected)));
	}
	// Old format versions are not read (backwards compatibility removed).
	for (uint16_t oldVer : { (uint16_t)1, (uint16_t)2 }) {
		std::vector<uint8_t> old = file;
		old[4] = (uint8_t)(oldVer & 0xFFu);
		old[5] = 0;
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::decodeFile(old.data(), old.size(), out));
	}
	// Multi-shard corruption: a wrong per-shard sec and an overlapping
	// payload offset (shard 1 pointing at shard 0) are rejected.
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
}

static void testShardBudgetChunking() {
	// 9,000 notes over many seconds -> 3 balanced shards of <= kShardNoteBudget
	// notes. Note elements stay exactly 8 bytes per note (16 with a hold);
	// only the per-shard markers and the tiny headers sit on top of the
	// 8/16 budget.
	std::vector<fvc8::Note> notes;
	for (int i = 0; i < 9000; ++i) {
		const double pos = 0.0005 * (double)i; // ~4.5 seconds, distinct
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
	uint64_t noteElems = 0, markers = 0, holds = 0, sumNotes = 0;
	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		fvc8::ShardStats st;
		CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, e));
		CHECK(fvc8::parseShardHeader(file.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
		CHECK(st.noteCount > 0 && st.noteCount <= fvc8::kShardNoteBudget);
		CHECK(st.incrementCount <= 64); // per-shard markers stay small
		CHECK(e.noteCount == st.noteCount);
		CHECK(e.sec == fvc8::secondOf(st.firstPos));
		const uint64_t h = fvc8::noteElemCount(st) - st.noteCount;
		CHECK((uint64_t)fvc8::noteElemCount(st) * 8ull == (uint64_t)st.noteCount * 8ull + h * 8ull);
		noteElems += fvc8::noteElemCount(st);
		markers += st.incrementCount;
		holds += h;
		sumNotes += st.noteCount;
	}
	CHECK(sumNotes == notes.size());
	CHECK(noteElems == notes.size() + holds);
	const uint64_t budget = (uint64_t)notes.size() * 8ull + holds * 8ull;
	CHECK(markers <= 150); // 39 per 3000-note shard in this pattern
	CHECK(file.size() == budget + markers * 8ull + fvc8::kHeaderBytes
		+ (uint64_t)sc * (fvc8::kDirEntryBytes + fvc8::kShardHeaderBytes));
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(notesEq(sortedByPos(decoded), notes));
	logFirstShards("9000-note multi-shard", file, 4);

	// Chords are never split across a shard boundary: 8192 notes -> 2 shards
	// of 4096, and a chord straddling index 4095/4096 pulls both notes into
	// the first shard.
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
		CHECK(notesEq(sortedByPos(cout), sortedByPos(chordNotes)));
	}
}

int main() {
	testIncrementMarkerIds();
	testLiteralInterleavedShape();
	testMarkerSweep();
	testRoundTrip();
	testRangeWrapAndSignBit();
	testRangesFromActualValues();
	testCorruptionRejected();
	testFileContainer();
	testMultiShardContainer();
	testOrderPaths();
	testOrderOptimality();
	testFuzzRoundTrip();
	testSizeReasonable();
	testShardBudgetChunking();
	std::printf("test_chart_format: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
