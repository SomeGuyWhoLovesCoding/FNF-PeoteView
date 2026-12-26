// FVC8 chart format tests — the uncompressed 64-bit-float interleaved codec
// in include/chart_format.h.
//
// These tests cover:
//   * the note element itself: [float64 position (sign bit = duration
//     follows)][float64 duration] — pure float64s; 8 bytes (64 bits) for a
//     note without a duration, 16 bytes (128 bits) with a duration;
//   * the shard's literal interleaved stream: varint IDs inline before the
//     note element they belong to, the literal shape the format spec gives;
//   * the three varint ID values [INF][INF] / [INF][0] / [0][INF] and the
//     incremental note loop (temporary lane/type/index start at zero and
//     increment on every ID hit, wrapping at the shard's actual range);
//   * the FVC8 file container and byte-for-byte agreement with a reference
//     encoder converted from the removed Haxe incremental-SoA logic.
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
static uint64_t elemAt(const std::vector<uint8_t>& payload, size_t i) {
	return fvc8::getU64(payload.data() + fvc8::kShardHeaderBytes + i * 8u);
}

// ---------------------------------------------------------------------------
// Reference encoder: a direct C++ conversion of the removed Haxe incremental
// SoA lines, written against the FVC8 spec independently of encodeShard.
// It walks the notes with temporary lane/type/index values starting at zero
// and emits one ID element per increment until the target is reached,
// wrapping at the actual range of each field. Then it emits the position
// (sign bit set when a duration exists) and the duration. The ID elements
// and the note elements are interleaved in that single flat stream.
// ---------------------------------------------------------------------------
static std::vector<uint8_t> referenceEncodeShard(const std::vector<fvc8::Note>& input) {
	std::vector<fvc8::Note> notes = input;
	uint32_t laneRange = 1, typeRange = 1, indexRange = 1;
	for (fvc8::Note& n : notes) {
		n.pos = (n.pos > 0.0 && std::isfinite(n.pos)) ? n.pos : 0.0;
		n.dur = (n.dur > 0.0 && std::isfinite(n.dur)) ? n.dur : 0.0;
		n.lane &= 0xFFu;
		n.type &= 0xFFFFFFu;
		laneRange = std::max(laneRange, n.lane + 1u);
		typeRange = std::max(typeRange, n.type + 1u);
		indexRange = std::max(indexRange, n.idx + 1u);
	}
	std::stable_sort(notes.begin(), notes.end(), [](const fvc8::Note& a, const fvc8::Note& b) { return a.pos < b.pos; });
	uint32_t lane = 0, type = 0, index = 0;
	uint64_t varintCount = 0;
	std::vector<uint64_t> elems;
	for (const fvc8::Note& n : notes) {
		while (lane != n.lane) {
			elems.push_back(fvc8::kVarintLaneId);
			++varintCount;
			lane = (lane + 1u) % laneRange;
		}
		while (type != n.type) {
			elems.push_back(fvc8::kVarintTypeId);
			++varintCount;
			type = (type + 1u) % typeRange;
		}
		while (index != n.idx) {
			elems.push_back(fvc8::kVarintIndexId);
			++varintCount;
			index = (index + 1u) % indexRange;
		}
		// The note element: [float64 position][float64 duration if sign bit].
		uint64_t p = fvc8::dblBits(n.pos);
		if (n.dur > 0.0) {
			p |= fvc8::kPosSignBit;
			elems.push_back(p);
			elems.push_back(fvc8::dblBits(n.dur));
		} else {
			elems.push_back(p);
		}
	}
	std::vector<uint8_t> out;
	fvc8::putU32(out, (uint32_t)elems.size());
	fvc8::putU32(out, (uint32_t)notes.size());
	fvc8::putU32(out, laneRange);
	fvc8::putU32(out, typeRange);
	fvc8::putU32(out, indexRange);
	fvc8::putU32(out, (uint32_t)varintCount);
	fvc8::putF64(out, notes.empty() ? 0.0 : notes.front().pos);
	fvc8::putF64(out, notes.empty() ? 0.0 : notes.back().pos);
	for (uint64_t e : elems) fvc8::putU64(out, e);
	return out;
}

static void testVarintIds() {
	// [INF][INF] -> high 32 bits 0x7FF00000 ("INF"), low 32 bits 0x7FF00000.
	CHECK(fvc8::kVarintLaneId == 0x7FF000007FF00000ull);
	CHECK((fvc8::kVarintLaneId >> 32) == 0x7FF00000ull);
	CHECK((fvc8::kVarintLaneId & 0xFFFFFFFFull) == 0x7FF00000ull);
	// [INF][0] -> +INF.
	CHECK(fvc8::kVarintTypeId == 0x7FF0000000000000ull);
	CHECK((fvc8::kVarintTypeId >> 32) == 0x7FF00000ull);
	CHECK((fvc8::kVarintTypeId & 0xFFFFFFFFull) == 0u);
	// [0][INF] -> high 32 bits zero, low 32 bits INF.
	CHECK(fvc8::kVarintIndexId == 0x000000007FF00000ull);
	CHECK((fvc8::kVarintIndexId >> 32) == 0u);
	CHECK((fvc8::kVarintIndexId & 0xFFFFFFFFull) == 0x7FF00000ull);
	// The three IDs are distinct and have their sign bit clear.
	CHECK(fvc8::kVarintLaneId != fvc8::kVarintTypeId);
	CHECK(fvc8::kVarintLaneId != fvc8::kVarintIndexId);
	CHECK(fvc8::kVarintTypeId != fvc8::kVarintIndexId);
	CHECK((fvc8::kVarintLaneId & fvc8::kPosSignBit) == 0ull);
	CHECK((fvc8::kVarintTypeId & fvc8::kPosSignBit) == 0ull);
	CHECK((fvc8::kVarintIndexId & fvc8::kPosSignBit) == 0ull);
	// None of the IDs is a valid position (the lane/type IDs are not finite;
	// the index ID is a subnormal no real chart position equals).
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kVarintLaneId)));
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kVarintTypeId)));
	CHECK(fvc8::bitsDbl(fvc8::kVarintIndexId) != 0.0);
	CHECK(fvc8::bitsDbl(fvc8::kVarintIndexId) > 0.0);
}

// The literal interleaved shard shape requested for the format:
//   [INF][INF][INF][0][0][INF][position][position][position][position]
//   [duration][0][INF][position][position][0][INF][position][duration]
//   [position][INF][INF][INF][0][0][INF][position][position][0][INF]
// built from real notes and compared element by element.
static void testLiteralInterleavedShape() {
	std::vector<fvc8::Note> notes;
	// lane 1, type 1, index 1..3 block (four notes at index 1, the 4th a hold;
	// two at index 2; a hold and a plain note at index 3).
	notes.push_back(mk(1.0, 0.0, 1, 1, 1));
	notes.push_back(mk(1.1, 0.0, 1, 1, 1));
	notes.push_back(mk(1.2, 0.0, 1, 1, 1));
	notes.push_back(mk(1.3, 0.25, 1, 1, 1));
	notes.push_back(mk(1.4, 0.0, 2, 1, 1));
	notes.push_back(mk(1.5, 0.0, 2, 1, 1));
	notes.push_back(mk(1.6, 0.5, 3, 1, 1));
	notes.push_back(mk(1.7, 0.0, 3, 1, 1));
	// lane 0, type 0, index 0 block (the two wrap-around hits).
	notes.push_back(mk(1.8, 0.0, 0, 0, 0));
	notes.push_back(mk(1.9, 0.0, 0, 0, 0));

	std::vector<uint8_t> payload;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), payload));
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
	CHECK(st.noteCount == 10);
	CHECK(st.laneRange == 2 && st.typeRange == 2 && st.indexRange == 4);
	CHECK(st.varintCount == 8);  // 2 lane + 2 type + 4 index
	CHECK(fvc8::noteElemCount(st) == 12); // 10 positions + 2 durations
	CHECK(st.elemCount == 20);

	const uint64_t L = fvc8::kVarintLaneId;
	const uint64_t T = fvc8::kVarintTypeId;
	const uint64_t I = fvc8::kVarintIndexId;
	const uint64_t pos1_3 = fvc8::dblBits(1.3) | fvc8::kPosSignBit;
	const uint64_t pos1_6 = fvc8::dblBits(1.6) | fvc8::kPosSignBit;
	const std::vector<uint64_t> expected = {
		L, T, I,                                   // lane 0->1, type 0->1, index 0->1
		fvc8::dblBits(1.0), fvc8::dblBits(1.1), fvc8::dblBits(1.2),
		pos1_3, fvc8::dblBits(0.25),               // 4th note carries a duration
		I,                                         // index 1->2
		fvc8::dblBits(1.4), fvc8::dblBits(1.5),
		I,                                         // index 2->3
		pos1_6, fvc8::dblBits(0.5),                // note with a duration
		fvc8::dblBits(1.7),
		L, T, I,                                   // lane 1->0, type 1->0, index 3->0
		fvc8::dblBits(1.8), fvc8::dblBits(1.9)
	};
	CHECK(expected.size() == st.elemCount);
	bool same = expected.size() == st.elemCount;
	for (size_t i = 0; same && i < expected.size(); ++i)
		if (elemAt(payload, i) != expected[i]) same = false;
	CHECK(same);
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out));
	CHECK(out.size() == notes.size());
	for (size_t i = 0; i < out.size() && i < notes.size(); ++i) CHECK(noteEq(out[i], notes[i]));
	CHECK(payload == referenceEncodeShard(notes));
}

static void testRoundTripAndReference() {
	std::vector<fvc8::Note> notes;
	// A 4-key-style chart across a few positions: lanes 0/1, type 0/1,
	// indices 0..3, notes with and without durations, plus repeated
	// positions (chords).
	notes.push_back(mk(0.125, 0.0, 0, 0, 0));
	notes.push_back(mk(0.125, 0.0, 1, 0, 0));
	notes.push_back(mk(0.25, 0.5, 2, 0, 0));
	notes.push_back(mk(0.25, 0.0, 3, 0, 0));
	notes.push_back(mk(0.5, 0.0, 0, 1, 1));
	notes.push_back(mk(0.75, 1.25, 1, 1, 1));
	notes.push_back(mk(1.0, 0.0, 2, 0, 0));
	notes.push_back(mk(1.0, 0.0, 0, 0, 0));
	notes.push_back(mk(1.5, 0.25, 3, 2, 1));

	std::vector<uint8_t> payload;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), payload));
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
	CHECK(st.noteCount == notes.size());
	CHECK(st.laneRange == 2);      // lanes 0..1 -> range 2
	CHECK(st.typeRange == 3);      // types 0..2 -> range 3
	CHECK(st.indexRange == 4);     // indices 0..3 -> range 4
	CHECK(st.firstPos == 0.125);
	CHECK(st.lastPos == 1.5);
	// The note elements are pure float64s: 9 notes, 3 of them with a
	// duration -> 9 position floats + 3 duration floats = 12 float64s
	// (9*8 + 3*8 bytes); the remaining 19 elements are varint IDs.
	CHECK(fvc8::noteElemCount(st) == 12);
	CHECK(st.varintCount == 19); // field hits for this 4-key-style chart
	CHECK(st.elemCount == 19 + 12);
	CHECK(payload.size() == fvc8::kShardHeaderBytes + (size_t)st.elemCount * 8u);

	// The encoder output must be byte-identical to the reference encoder
	// converted from the Haxe incremental note loop.
	const std::vector<uint8_t> ref = referenceEncodeShard(notes);
	CHECK(payload == ref);

	std::vector<fvc8::Note> decoded;
	fvc8::ShardStats st2;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), decoded, &st2));
	CHECK(decoded.size() == notes.size());
	CHECK(st2.elemCount == st.elemCount && st2.varintCount == st.varintCount);
	// Stable position sort: same-position chords keep their input order.
	for (size_t i = 0; i < decoded.size() && i < notes.size(); ++i) CHECK(noteEq(decoded[i], notes[i]));

	// Explicit interleaved stream layout for a tiny shard:
	//   n1 = (pos 1.0, lane 0, type 0, idx 0)  -> just the position
	//   n2 = (pos 2.0, lane 1, type 0, idx 2)  -> lane ID, index ID x2, pos
	std::vector<fvc8::Note> tiny;
	tiny.push_back(mk(1.0, 0.0, 0, 0, 0));
	tiny.push_back(mk(2.0, 0.0, 2, 0, 1));
	std::vector<uint8_t> tinyPayload;
	CHECK(fvc8::encodeShard(tiny.data(), tiny.size(), tinyPayload));
	fvc8::ShardStats ts;
	CHECK(fvc8::parseShardHeader(tinyPayload.data(), tinyPayload.size(), ts));
	CHECK(ts.laneRange == 2);
	CHECK(ts.typeRange == 1);
	CHECK(ts.indexRange == 3);
	CHECK(ts.elemCount == 5);
	CHECK(ts.varintCount == 3);           // lane ID + two index IDs
	CHECK(fvc8::noteElemCount(ts) == 2);  // two note positions, no durations
	CHECK(elemAt(tinyPayload, 0) == fvc8::dblBits(1.0));           // first note has no increments
	CHECK(elemAt(tinyPayload, 1) == fvc8::kVarintLaneId);        // 0 -> 1
	CHECK(elemAt(tinyPayload, 2) == fvc8::kVarintIndexId);       // 0 -> 1
	CHECK(elemAt(tinyPayload, 3) == fvc8::kVarintIndexId);       // 1 -> 2
	CHECK(elemAt(tinyPayload, 4) == fvc8::dblBits(2.0));         // position
	std::vector<fvc8::Note> tinyOut;
	CHECK(fvc8::decodeShard(tinyPayload.data(), tinyPayload.size(), tinyOut));
	CHECK(tinyOut.size() == 2);
	CHECK(noteEq(tinyOut[0], tiny[0]));
	CHECK(noteEq(tinyOut[1], tiny[1]));
}

static void testRangeWrapAndSignBit() {
	// A full cycle 0 -> 3 -> 0 at range 4: three index hits up, then ONE
	// hit wraps 3 -> 0 (the increment count is modulo the actual range).
	std::vector<fvc8::Note> notes;
	notes.push_back(mk(0.1, 0.0, 3, 0, 0));
	notes.push_back(mk(0.2, 0.0, 0, 0, 0));
	notes.push_back(mk(0.3, 0.0, 2, 0, 0));
	std::vector<uint8_t> payload;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), payload));
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), st));
	CHECK(st.indexRange == 4);
	CHECK(st.varintCount == 3 + 1 + 2);
	// note1: 3 index hits + pos; note2: 1 index hit + pos; note3: 2 hits + pos.
	CHECK(st.elemCount == 3 + 1 + 1 + 1 + 2 + 1);
	CHECK(payload == referenceEncodeShard(notes));
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out));
	CHECK(out.size() == 3);
	CHECK(out[0].idx == 3 && out[1].idx == 0 && out[2].idx == 2);
	CHECK(out[0].lane == 0 && out[1].lane == 0 && out[2].lane == 0);
	CHECK(out[0].type == 0 && out[1].type == 0 && out[2].type == 0);

	// Sign bit of a position = "a duration element follows". The note
	// element itself is 8 bytes without a duration, 16 bytes with one.
	std::vector<fvc8::Note> holds;
	holds.push_back(mk(1.25, 0.0, 0, 0, 0));     // 8-byte note element
	holds.push_back(mk(2.5, 0.75, 0, 0, 0));     // 16-byte note element
	std::vector<uint8_t> hp;
	CHECK(fvc8::encodeShard(holds.data(), holds.size(), hp));
	fvc8::ShardStats hs;
	CHECK(fvc8::parseShardHeader(hp.data(), hp.size(), hs));
	CHECK(hs.elemCount == 3); // pos + pos + dur
	CHECK(fvc8::noteElemCount(hs) == 3);
	CHECK(hp.size() == fvc8::kShardHeaderBytes + 3 * 8);
	const uint64_t plainBits = elemAt(hp, 0);
	const uint64_t holdPosBits = elemAt(hp, 1);
	const uint64_t holdDurBits = elemAt(hp, 2);
	CHECK((plainBits & fvc8::kPosSignBit) == 0ull);
	CHECK(fvc8::bitsDbl(plainBits) == 1.25);
	CHECK((holdPosBits & fvc8::kPosSignBit) != 0ull);           // sign bit = has duration
	CHECK(fvc8::bitsDbl(holdPosBits & ~fvc8::kPosSignBit) == 2.5); // position is positive
	CHECK(fvc8::bitsDbl(holdDurBits) == 0.75);
	CHECK((holdDurBits & fvc8::kPosSignBit) == 0ull);
	std::vector<fvc8::Note> hout;
	CHECK(fvc8::decodeShard(hp.data(), hp.size(), hout));
	CHECK(hout.size() == 2);
	CHECK(hout[0].dur == 0.0 && hout[1].dur == 0.75);
	CHECK(hout[1].pos == 2.5);
}

static void testRangeFromActualValues() {
	// Fields whose only value is 0 have range 1: no ID is ever emitted for
	// them, so a plain single-lane/single-type/single-index chart costs
	// exactly 8 bytes per note element (no duration -> no extra float64).
	std::vector<fvc8::Note> flat;
	for (int i = 0; i < 100; ++i) flat.push_back(mk(0.01 * i, 0.0, 0, 0, 0));
	std::vector<uint8_t> fp;
	CHECK(fvc8::encodeShard(flat.data(), flat.size(), fp));
	fvc8::ShardStats fs;
	CHECK(fvc8::parseShardHeader(fp.data(), fp.size(), fs));
	CHECK(fs.laneRange == 1 && fs.typeRange == 1 && fs.indexRange == 1);
	CHECK(fs.varintCount == 0);
	CHECK(fs.elemCount == 100);
	CHECK(fp.size() == fvc8::kShardHeaderBytes + 100 * 8); // 8.000 bytes/note

	// A note with a duration costs 16 bytes of note element.
	std::vector<fvc8::Note> oneHold;
	oneHold.push_back(mk(1.0, 0.5, 0, 0, 0));
	std::vector<uint8_t> oneHoldBytes;
	CHECK(fvc8::encodeShard(oneHold.data(), oneHold.size(), oneHoldBytes));
	CHECK(oneHoldBytes.size() == fvc8::kShardHeaderBytes + 16);

	// A sparse high value still counts from 0 up to the actual maximum:
	// index 5 with range 6 needs 5 index hits on its first appearance.
	std::vector<fvc8::Note> sparse;
	sparse.push_back(mk(1.0, 0.0, 5, 0, 0));
	std::vector<uint8_t> sp;
	CHECK(fvc8::encodeShard(sparse.data(), sparse.size(), sp));
	fvc8::ShardStats ss;
	CHECK(fvc8::parseShardHeader(sp.data(), sp.size(), ss));
	CHECK(ss.indexRange == 6);
	CHECK(ss.varintCount == 5);
	CHECK(ss.elemCount == 5 + 1);
	CHECK(elemAt(sp, 0) == fvc8::kVarintIndexId);
	CHECK(elemAt(sp, 4) == fvc8::kVarintIndexId);
	CHECK(elemAt(sp, 5) == fvc8::dblBits(1.0));
	CHECK(sp == referenceEncodeShard(sparse));

	// Positions <= 0 / NaN clamp to 0; durations <= 0 / NaN become 0; the
	// high bits of type/lane are masked to their chart fields.
	std::vector<fvc8::Note> clamped;
	clamped.push_back(mk(-3.5, -1.0, 0, 0, 0));
	clamped.push_back(mk(std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), 0, 0, 0));
	clamped.push_back(mk(1.0, std::numeric_limits<double>::quiet_NaN(), 0, 0xFF000005u, 0x1FFu));
	std::vector<uint8_t> cp;
	CHECK(fvc8::encodeShard(clamped.data(), clamped.size(), cp));
	CHECK(cp == referenceEncodeShard(clamped));
	std::vector<fvc8::Note> cout;
	CHECK(fvc8::decodeShard(cp.data(), cp.size(), cout));
	CHECK(cout.size() == 3);
	CHECK(cout[0].pos == 0.0 && cout[0].dur == 0.0);
	CHECK(cout[1].pos == 0.0 && cout[1].dur == 0.0);
	CHECK(cout[2].pos == 1.0 && cout[2].dur == 0.0);
	CHECK(cout[2].type == 5u);
	CHECK(cout[2].lane == 0xFFu);

	// Absurd field values (billions of unary increments) are rejected by
	// the per-shard safety bound instead of exhausting memory; index
	// 0xFFFFFFFF (not expressible as a 32-bit range max+1) is rejected too.
	{
		std::vector<fvc8::Note> huge;
		huge.push_back(mk(1.0, 0.0, 0xFFFFFFFEu, 0, 0));
		std::vector<uint8_t> hp;
		CHECK(!fvc8::encodeShard(huge.data(), huge.size(), hp));
		std::vector<fvc8::Note> maxIdx;
		maxIdx.push_back(mk(1.0, 0.0, 0xFFFFFFFFu, 0, 0));
		CHECK(!fvc8::encodeShard(maxIdx.data(), maxIdx.size(), hp));
		// A position whose 64-bit pattern equals the index varint ID would be
		// read back as a varint, not a position: rejected on encode.
		const double idPosVal = fvc8::bitsDbl(fvc8::kVarintIndexId);
		CHECK(idPosVal > 0.0); // otherwise normPos would clamp it to 0
		std::vector<fvc8::Note> idPos;
		idPos.push_back(mk(idPosVal, 0.0, 0, 0, 0));
		CHECK(!fvc8::encodeShard(idPos.data(), idPos.size(), hp));
		idPos[0] = mk(idPosVal, 0.25, 0, 0, 0);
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
	CHECK(es.noteCount == 0 && es.elemCount == 0);
	CHECK(es.laneRange == 1 && es.typeRange == 1 && es.indexRange == 1);
}

static void testCorruptionRejected() {
	std::vector<fvc8::Note> notes;
	notes.push_back(mk(1.0, 0.5, 1, 0, 0));
	notes.push_back(mk(2.0, 0.0, 0, 1, 1));
	std::vector<uint8_t> p;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), p));
	std::vector<fvc8::Note> out;
	fvc8::ShardStats st;

	// Truncated payload / header.
	CHECK(!fvc8::decodeShard(p.data(), p.size() - 1, out));
	CHECK(!fvc8::decodeShard(p.data(), 16, out));
	CHECK(!fvc8::parseShardHeader(p.data(), p.size() - 1, st));

	// Corrupted header fields.
	{
		std::vector<uint8_t> b = p;
		b[8] = 0; b[9] = 0; b[10] = 0; b[11] = 0; // laneRange = 0
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		b[12] = 0; b[13] = 0; b[14] = 0; b[15] = 0; // typeRange = 0
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		b[16] = 0; b[17] = 0; b[18] = 0; b[19] = 0; // indexRange = 0
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		b[20] = 1; // varintCount disagrees with the ID elements present
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		const uint32_t elemCount = fvc8::getU32(b.data());
		fvc8::writeU32At(b, 0, elemCount + 1); // elemCount does not match bytes
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		fvc8::writeU32At(b, 4, fvc8::getU32(b.data() + 4) + 1); // noteCount too big
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// Hand-built minimal shard: 40-byte header, all ranges 1, no varints.
	auto minimal = [](std::vector<uint8_t>& b, uint32_t elemCount, uint32_t noteCount,
			uint32_t varintCount) {
		b.assign(fvc8::kShardHeaderBytes + (size_t)elemCount * 8u, 0);
		fvc8::writeU32At(b, 0, elemCount);
		fvc8::writeU32At(b, 4, noteCount);
		fvc8::writeU32At(b, 8, 1);
		fvc8::writeU32At(b, 12, 1);
		fvc8::writeU32At(b, 16, 1);
		fvc8::writeU32At(b, 20, varintCount);
		const double one = 1.0;
		std::memcpy(b.data() + 24, &one, 8);
		std::memcpy(b.data() + 32, &one, 8);
	};
	// A position with the duration sign bit but no duration element after it.
	{
		std::vector<uint8_t> b;
		minimal(b, 1, 1, 0);
		uint64_t pbits = fvc8::dblBits(1.0) | fvc8::kPosSignBit;
		std::memcpy(b.data() + fvc8::kShardHeaderBytes, &pbits, 8);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// A duration float64 whose own sign bit is set (negative) is rejected.
	{
		std::vector<uint8_t> b;
		minimal(b, 2, 1, 0);
		const double pos = 1.0;
		uint64_t pbits = fvc8::dblBits(pos) | fvc8::kPosSignBit;
		const double negDur = -0.5;
		uint64_t dbits = fvc8::dblBits(negDur);
		std::memcpy(b.data() + fvc8::kShardHeaderBytes, &pbits, 8);
		std::memcpy(b.data() + fvc8::kShardHeaderBytes + 8, &dbits, 8);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// A zero duration is rejected (a sign-bit position must carry a > 0 duration).
	{
		std::vector<uint8_t> b;
		minimal(b, 2, 1, 0);
		const double pos = 1.0;
		uint64_t pbits = fvc8::dblBits(pos) | fvc8::kPosSignBit;
		const double zero = 0.0;
		uint64_t dbits = fvc8::dblBits(zero);
		std::memcpy(b.data() + fvc8::kShardHeaderBytes, &pbits, 8);
		std::memcpy(b.data() + fvc8::kShardHeaderBytes + 8, &dbits, 8);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// A negative position is not a valid position element.
	{
		std::vector<uint8_t> b;
		minimal(b, 1, 1, 0);
		uint64_t pbits = fvc8::dblBits(-1.0);
		std::memcpy(b.data() + fvc8::kShardHeaderBytes, &pbits, 8);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// A non-finite non-ID float64 is rejected as a position.
	{
		std::vector<uint8_t> b;
		minimal(b, 1, 1, 0);
		uint64_t pbits = 0x7FF0000000000001ull; // NaN, not a varint ID
		std::memcpy(b.data() + fvc8::kShardHeaderBytes, &pbits, 8);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// An ID-only tail with no note must not satisfy noteCount.
	{
		std::vector<uint8_t> b;
		b.assign(fvc8::kShardHeaderBytes + 8, 0);
		fvc8::writeU32At(b, 0, 1);
		fvc8::writeU32At(b, 4, 1);
		fvc8::writeU32At(b, 8, 2);
		fvc8::writeU32At(b, 12, 1);
		fvc8::writeU32At(b, 16, 1);
		uint64_t id = fvc8::kVarintLaneId;
		std::memcpy(b.data() + fvc8::kShardHeaderBytes, &id, 8);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	// Out-of-order positions inside one shard are rejected.
	{
		std::vector<uint8_t> b;
		minimal(b, 2, 2, 0);
		const double p1 = 2.0, p0 = 1.0;
		std::memcpy(b.data() + 24, &p1, 8);
		std::memcpy(b.data() + 32, &p1, 8);
		uint64_t a = fvc8::dblBits(2.0), c = fvc8::dblBits(1.0);
		std::memcpy(b.data() + fvc8::kShardHeaderBytes, &a, 8);
		std::memcpy(b.data() + fvc8::kShardHeaderBytes + 8, &c, 8);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
}

static void testFileContainer() {
	std::vector<fvc8::Note> notes;
	notes.push_back(mk(2.25, 0.0, 0, 0, 0));   // out of order on purpose
	notes.push_back(mk(0.125, 0.0, 0, 0, 0));
	notes.push_back(mk(1.5, 0.5, 2, 1, 1));
	notes.push_back(mk(0.75, 0.0, 1, 0, 0));
	notes.push_back(mk(0.5, 0.0, 3, 0, 0));
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(notes, file));
	CHECK(file.size() >= fvc8::kHeaderBytes);
	CHECK(std::memcmp(file.data(), "FVC8", 4) == 0);
	// No compression: the file must not carry a zstd frame magic.
	const uint8_t zstdMagic[4] = { 0x28, 0xB5, 0x2F, 0xFD };
	CHECK(std::search(file.begin(), file.end(), zstdMagic, zstdMagic + 4) == file.end());

	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	CHECK(fvc8::parseFile(file.data(), file.size(), shardCount, totalNotes));
	CHECK(shardCount == 3);   // seconds 0, 1, 2
	CHECK(totalNotes == 5);
	CHECK(fvc8::getU64(file.data() + 32) == fvc8::kHeaderBytes + shardCount * fvc8::kDirEntryBytes);

	fvc8::DirEntry e0, e1, e2;
	CHECK(fvc8::dirEntryAt(file.data(), file.size(), 0, e0));
	CHECK(fvc8::dirEntryAt(file.data(), file.size(), 1, e1));
	CHECK(fvc8::dirEntryAt(file.data(), file.size(), 2, e2));
	CHECK(e0.sec == 0 && e0.noteCount == 3 && e0.firstPos == 0.125 && e0.lastPos == 0.75);
	CHECK(e1.sec == 1 && e1.noteCount == 1 && e1.firstPos == 1.5 && e1.lastPos == 1.5);
	CHECK(e2.sec == 2 && e2.noteCount == 1 && e2.firstPos == 2.25 && e2.lastPos == 2.25);
	CHECK(e0.payloadOffset == fvc8::kHeaderBytes + 3 * fvc8::kDirEntryBytes);
	CHECK(e1.payloadOffset == e0.payloadOffset + e0.payloadBytes);
	CHECK(e2.payloadOffset == e1.payloadOffset + e1.payloadBytes);
	CHECK(e2.payloadOffset + e2.payloadBytes == file.size());

	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(decoded.size() == 5);
	std::vector<fvc8::Note> sorted = notes;
	std::stable_sort(sorted.begin(), sorted.end(), [](const fvc8::Note& a, const fvc8::Note& b) { return a.pos < b.pos; });
	for (size_t i = 0; i < sorted.size(); ++i) CHECK(noteEq(decoded[i], sorted[i]));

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
		// A corrupt header claiming billions of notes is rejected by the
		// directory count check before any large reserve happens.
		std::vector<uint8_t> bad = file;
		const uint64_t huge = 0xFFFFFFFFull;
		std::memcpy(bad.data() + 24, &huge, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
	}
}

static void testSizeReasonable() {
	// A typical 4-key pattern over 8 seconds: alternating lanes 0/1, type 0,
	// indices 0..3 and every 4th note a short hold. The uncompressed FVC8
	// stream must stay close to the 24-byte raw note (no compression used).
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
	std::printf("  [size] 2000-note 4K chart: %llu bytes (%.2f bytes/note)\n",
		(unsigned long long)file.size(), (double)file.size() / (double)notes.size());
	CHECK(file.size() < (size_t)notes.size() * 32u);
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(decoded.size() == notes.size());
	for (size_t i = 0; i < notes.size(); ++i) CHECK(noteEq(decoded[i], notes[i]));
}

int main() {
	testVarintIds();
	testLiteralInterleavedShape();
	testRoundTripAndReference();
	testRangeWrapAndSignBit();
	testRangeFromActualValues();
	testCorruptionRejected();
	testFileContainer();
	testSizeReasonable();
	std::printf("test_chart_format: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
