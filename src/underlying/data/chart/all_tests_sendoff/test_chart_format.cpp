// FVC7 chart format tests — the uncompressed incremental structure-of-arrays
// codec in include/chart_format.h.
//
// These tests cover:
//   * the three varint ID values [INF][INF] / [INF][0] / [0][INF];
//   * the incremental note loop (temporary lane/type/index start at zero and
//     increment on every ID hit, wrapping at the shard's actual range);
//   * the position sign bit = "duration follows";
//   * the flat uncompressed element stream and the FVC7 file container;
//   * byte-for-byte agreement with a reference encoder converted from the
//     removed Haxe incremental-SoA logic.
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

static fvc7::Note mk(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
	fvc7::Note n;
	n.pos = pos; n.dur = dur; n.idx = idx; n.type = type; n.lane = lane;
	return n;
}
static bool noteEq(const fvc7::Note& a, const fvc7::Note& b) {
	return a.pos == b.pos && a.dur == b.dur && a.idx == b.idx && a.type == b.type && a.lane == b.lane;
}
static uint64_t elemAt(const std::vector<uint8_t>& payload, size_t i) {
	return fvc7::getU64(payload.data() + fvc7::kShardHeaderBytes + i * 8u);
}

// ---------------------------------------------------------------------------
// Reference encoder: a direct C++ conversion of the removed Haxe incremental
// SoA lines. It walks the notes with temporary lane/type/index values starting
// at zero and emits one ID element per increment until the target is reached,
// wrapping at the actual range of each field. Then it emits the position
// (sign bit set when a duration exists) and the duration.
// ---------------------------------------------------------------------------
static std::vector<uint8_t> referenceEncodeShard(const std::vector<fvc7::Note>& input) {
	std::vector<fvc7::Note> notes = input;
	uint32_t laneRange = 1, typeRange = 1, indexRange = 1;
	for (fvc7::Note& n : notes) {
		n.pos = (n.pos > 0.0 && std::isfinite(n.pos)) ? n.pos : 0.0;
		n.dur = (n.dur > 0.0 && std::isfinite(n.dur)) ? n.dur : 0.0;
		n.lane &= 0xFFu;
		n.type &= 0xFFFFFFu;
		laneRange = std::max(laneRange, n.lane + 1u);
		typeRange = std::max(typeRange, n.type + 1u);
		indexRange = std::max(indexRange, n.idx + 1u);
	}
	std::stable_sort(notes.begin(), notes.end(), [](const fvc7::Note& a, const fvc7::Note& b) { return a.pos < b.pos; });
	uint32_t lane = 0, type = 0, index = 0;
	std::vector<uint64_t> elems;
	for (const fvc7::Note& n : notes) {
		while (lane != n.lane) {
			elems.push_back(fvc7::kVarintLaneId);
			lane = (lane + 1u) % laneRange;
		}
		while (type != n.type) {
			elems.push_back(fvc7::kVarintTypeId);
			type = (type + 1u) % typeRange;
		}
		while (index != n.idx) {
			elems.push_back(fvc7::kVarintIndexId);
			index = (index + 1u) % indexRange;
		}
		uint64_t p = fvc7::dblBits(n.pos);
		if (n.dur > 0.0) {
			p |= fvc7::kPosSignBit;
			elems.push_back(p);
			elems.push_back(fvc7::dblBits(n.dur));
		} else {
			elems.push_back(p);
		}
	}
	std::vector<uint8_t> out;
	fvc7::putU32(out, (uint32_t)elems.size());
	fvc7::putU32(out, (uint32_t)notes.size());
	fvc7::putU32(out, laneRange);
	fvc7::putU32(out, typeRange);
	fvc7::putU32(out, indexRange);
	fvc7::putU32(out, 0u);
	fvc7::putF64(out, notes.empty() ? 0.0 : notes.front().pos);
	fvc7::putF64(out, notes.empty() ? 0.0 : notes.back().pos);
	for (uint64_t e : elems) fvc7::putU64(out, e);
	return out;
}

static void testVarintIds() {
	// [INF][INF] -> high 32 bits 0x7FF00000 ("INF"), low 32 bits 0x7FF00000.
	CHECK(fvc7::kVarintLaneId == 0x7FF000007FF00000ull);
	CHECK((fvc7::kVarintLaneId >> 32) == 0x7FF00000ull);
	CHECK((fvc7::kVarintLaneId & 0xFFFFFFFFull) == 0x7FF00000ull);
	// [INF][0] -> +INF.
	CHECK(fvc7::kVarintTypeId == 0x7FF0000000000000ull);
	CHECK((fvc7::kVarintTypeId >> 32) == 0x7FF00000ull);
	CHECK((fvc7::kVarintTypeId & 0xFFFFFFFFull) == 0u);
	// [0][INF] -> high 32 bits zero, low 32 bits INF.
	CHECK(fvc7::kVarintIndexId == 0x000000007FF00000ull);
	CHECK((fvc7::kVarintIndexId >> 32) == 0u);
	CHECK((fvc7::kVarintIndexId & 0xFFFFFFFFull) == 0x7FF00000ull);
	// The three IDs are distinct and have their sign bit clear.
	CHECK(fvc7::kVarintLaneId != fvc7::kVarintTypeId);
	CHECK(fvc7::kVarintLaneId != fvc7::kVarintIndexId);
	CHECK(fvc7::kVarintTypeId != fvc7::kVarintIndexId);
	CHECK((fvc7::kVarintLaneId & fvc7::kPosSignBit) == 0ull);
	CHECK((fvc7::kVarintTypeId & fvc7::kPosSignBit) == 0ull);
	CHECK((fvc7::kVarintIndexId & fvc7::kPosSignBit) == 0ull);
	// None of the IDs is a valid position (the lane/type IDs are not finite;
	// the index ID is a subnormal no real chart position equals).
	CHECK(!std::isfinite(fvc7::bitsDbl(fvc7::kVarintLaneId)));
	CHECK(!std::isfinite(fvc7::bitsDbl(fvc7::kVarintTypeId)));
	CHECK(fvc7::bitsDbl(fvc7::kVarintIndexId) != 0.0);
	CHECK(fvc7::bitsDbl(fvc7::kVarintIndexId) > 0.0);
}

static void testRoundTripAndReference() {
	std::vector<fvc7::Note> notes;
	// A 4-key-style chart across a few positions: lanes 0/1, type 0/1,
	// indices 0..3, taps and holds, plus repeated positions (chords).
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
	CHECK(fvc7::encodeShard(notes.data(), notes.size(), payload));
	fvc7::ShardStats st;
	CHECK(fvc7::parseShardHeader(payload.data(), payload.size(), st));
	CHECK(st.noteCount == notes.size());
	CHECK(st.laneRange == 2);      // lanes 0..1 -> range 2
	CHECK(st.typeRange == 3);      // types 0..2 -> range 3
	CHECK(st.indexRange == 4);     // indices 0..3 -> range 4
	CHECK(st.firstPos == 0.125);
	CHECK(st.lastPos == 1.5);

	// The encoder output must be byte-identical to the reference encoder
	// converted from the Haxe incremental note loop.
	const std::vector<uint8_t> ref = referenceEncodeShard(notes);
	CHECK(payload == ref);

	std::vector<fvc7::Note> decoded;
	fvc7::ShardStats st2;
	CHECK(fvc7::decodeShard(payload.data(), payload.size(), decoded, &st2));
	CHECK(decoded.size() == notes.size());
	CHECK(st2.elemCount == st.elemCount);
	// Stable position sort: same-position chords keep their input order.
	CHECK(decoded.size() == notes.size());
	for (size_t i = 0; i < decoded.size() && i < notes.size(); ++i) CHECK(noteEq(decoded[i], notes[i]));

	// Explicit stream layout for a tiny shard:
	//   n1 = (pos 1.0, lane 0, type 0, idx 0)  -> just the position
	//   n2 = (pos 2.0, lane 1, type 0, idx 2)  -> lane ID, index ID x2, pos
	std::vector<fvc7::Note> tiny;
	tiny.push_back(mk(1.0, 0.0, 0, 0, 0));
	tiny.push_back(mk(2.0, 0.0, 2, 0, 1));
	std::vector<uint8_t> tinyPayload;
	CHECK(fvc7::encodeShard(tiny.data(), tiny.size(), tinyPayload));
	fvc7::ShardStats ts;
	CHECK(fvc7::parseShardHeader(tinyPayload.data(), tinyPayload.size(), ts));
	CHECK(ts.laneRange == 2);
	CHECK(ts.typeRange == 1);
	CHECK(ts.indexRange == 3);
	CHECK(ts.elemCount == 5);
	CHECK(elemAt(tinyPayload, 0) == fvc7::dblBits(1.0));           // first note has no increments
	CHECK(elemAt(tinyPayload, 1) == fvc7::kVarintLaneId);        // 0 -> 1
	CHECK(elemAt(tinyPayload, 2) == fvc7::kVarintIndexId);       // 0 -> 1
	CHECK(elemAt(tinyPayload, 3) == fvc7::kVarintIndexId);       // 1 -> 2
	CHECK(elemAt(tinyPayload, 4) == fvc7::dblBits(2.0));         // position
	std::vector<fvc7::Note> tinyOut;
	CHECK(fvc7::decodeShard(tinyPayload.data(), tinyPayload.size(), tinyOut));
	CHECK(tinyOut.size() == 2);
	CHECK(noteEq(tinyOut[0], tiny[0]));
	CHECK(noteEq(tinyOut[1], tiny[1]));
}

static void testRangeWrapAndSignBit() {
	// A full cycle 0 -> 3 -> 0 at range 4: three index hits up, then ONE
	// hit wraps 3 -> 0 (the increment count is modulo the actual range).
	std::vector<fvc7::Note> notes;
	notes.push_back(mk(0.1, 0.0, 3, 0, 0));
	notes.push_back(mk(0.2, 0.0, 0, 0, 0));
	notes.push_back(mk(0.3, 0.0, 2, 0, 0));
	std::vector<uint8_t> payload;
	CHECK(fvc7::encodeShard(notes.data(), notes.size(), payload));
	fvc7::ShardStats st;
	CHECK(fvc7::parseShardHeader(payload.data(), payload.size(), st));
	CHECK(st.indexRange == 4);
	// note1: 3 index hits + pos; note2: 1 index hit + pos; note3: 2 hits + pos.
	CHECK(st.elemCount == 3 + 1 + 1 + 1 + 2 + 1);
	CHECK(payload == referenceEncodeShard(notes));
	std::vector<fvc7::Note> out;
	CHECK(fvc7::decodeShard(payload.data(), payload.size(), out));
	CHECK(out.size() == 3);
	CHECK(out[0].idx == 3 && out[1].idx == 0 && out[2].idx == 2);
	CHECK(out[0].lane == 0 && out[1].lane == 0 && out[2].lane == 0);
	CHECK(out[0].type == 0 && out[1].type == 0 && out[2].type == 0);

	// Sign bit of a position = "a duration element follows".
	std::vector<fvc7::Note> holds;
	holds.push_back(mk(1.25, 0.0, 0, 0, 0));     // tap
	holds.push_back(mk(2.5, 0.75, 0, 0, 0));     // hold
	std::vector<uint8_t> hp;
	CHECK(fvc7::encodeShard(holds.data(), holds.size(), hp));
	fvc7::ShardStats hs;
	CHECK(fvc7::parseShardHeader(hp.data(), hp.size(), hs));
	CHECK(hs.elemCount == 3); // pos(tap) + pos(hold) + dur
	const uint64_t tapBits = elemAt(hp, 0);
	const uint64_t holdPosBits = elemAt(hp, 1);
	const uint64_t holdDurBits = elemAt(hp, 2);
	CHECK((tapBits & fvc7::kPosSignBit) == 0ull);
	CHECK(fvc7::bitsDbl(tapBits) == 1.25);
	CHECK((holdPosBits & fvc7::kPosSignBit) != 0ull);           // sign bit = has duration
	CHECK(fvc7::bitsDbl(holdPosBits & ~fvc7::kPosSignBit) == 2.5); // position is positive
	CHECK(fvc7::bitsDbl(holdDurBits) == 0.75);
	std::vector<fvc7::Note> hout;
	CHECK(fvc7::decodeShard(hp.data(), hp.size(), hout));
	CHECK(hout.size() == 2);
	CHECK(hout[0].dur == 0.0 && hout[1].dur == 0.75);
	CHECK(hout[1].pos == 2.5);
}

static void testRangeFromActualValues() {
	// Fields whose only value is 0 have range 1: no ID is ever emitted for
	// them, so a plain single-lane/single-type/single-index chart costs one
	// element (8 bytes) per tap note.
	std::vector<fvc7::Note> flat;
	for (int i = 0; i < 100; ++i) flat.push_back(mk(0.01 * i, 0.0, 0, 0, 0));
	std::vector<uint8_t> fp;
	CHECK(fvc7::encodeShard(flat.data(), flat.size(), fp));
	fvc7::ShardStats fs;
	CHECK(fvc7::parseShardHeader(fp.data(), fp.size(), fs));
	CHECK(fs.laneRange == 1 && fs.typeRange == 1 && fs.indexRange == 1);
	CHECK(fs.elemCount == 100);
	CHECK(fp.size() == fvc7::kShardHeaderBytes + 100 * 8);

	// A sparse high value still counts from 0 up to the actual maximum:
	// index 5 with range 6 needs 5 index hits on its first appearance.
	std::vector<fvc7::Note> sparse;
	sparse.push_back(mk(1.0, 0.0, 5, 0, 0));
	std::vector<uint8_t> sp;
	CHECK(fvc7::encodeShard(sparse.data(), sparse.size(), sp));
	fvc7::ShardStats ss;
	CHECK(fvc7::parseShardHeader(sp.data(), sp.size(), ss));
	CHECK(ss.indexRange == 6);
	CHECK(ss.elemCount == 5 + 1);
	CHECK(sp == referenceEncodeShard(sparse));

	// Positions <= 0 / NaN clamp to 0; durations <= 0 / NaN become taps; the
	// high bits of type/lane are masked to their chart fields.
	std::vector<fvc7::Note> clamped;
	clamped.push_back(mk(-3.5, -1.0, 0, 0, 0));
	clamped.push_back(mk(std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), 0, 0, 0));
	clamped.push_back(mk(1.0, std::numeric_limits<double>::quiet_NaN(), 0, 0xFF000005u, 0x1FFu));
	std::vector<uint8_t> cp;
	CHECK(fvc7::encodeShard(clamped.data(), clamped.size(), cp));
	CHECK(cp == referenceEncodeShard(clamped));
	std::vector<fvc7::Note> cout;
	CHECK(fvc7::decodeShard(cp.data(), cp.size(), cout));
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
		std::vector<fvc7::Note> huge;
		huge.push_back(mk(1.0, 0.0, 0xFFFFFFFEu, 0, 0));
		std::vector<uint8_t> hp;
		CHECK(!fvc7::encodeShard(huge.data(), huge.size(), hp));
		std::vector<fvc7::Note> maxIdx;
		maxIdx.push_back(mk(1.0, 0.0, 0xFFFFFFFFu, 0, 0));
		CHECK(!fvc7::encodeShard(maxIdx.data(), maxIdx.size(), hp));
	}

	// Empty shard.
	std::vector<uint8_t> empty;
	CHECK(fvc7::encodeShard(nullptr, 0, empty));
	CHECK(empty.size() == fvc7::kShardHeaderBytes);
	std::vector<fvc7::Note> eout;
	fvc7::ShardStats es;
	CHECK(fvc7::decodeShard(empty.data(), empty.size(), eout, &es));
	CHECK(eout.empty());
	CHECK(es.noteCount == 0 && es.elemCount == 0);
	CHECK(es.laneRange == 1 && es.typeRange == 1 && es.indexRange == 1);
}

static void testCorruptionRejected() {
	std::vector<fvc7::Note> notes;
	notes.push_back(mk(1.0, 0.5, 1, 0, 0));
	notes.push_back(mk(2.0, 0.0, 0, 1, 1));
	std::vector<uint8_t> p;
	CHECK(fvc7::encodeShard(notes.data(), notes.size(), p));
	std::vector<fvc7::Note> out;
	fvc7::ShardStats st;

	// Truncated payload / header.
	CHECK(!fvc7::decodeShard(p.data(), p.size() - 1, out));
	CHECK(!fvc7::decodeShard(p.data(), 16, out));
	CHECK(!fvc7::parseShardHeader(p.data(), p.size() - 1, st));

	// Corrupted header fields.
	{
		std::vector<uint8_t> b = p;
		b[8] = 0; b[9] = 0; b[10] = 0; b[11] = 0; // laneRange = 0
		CHECK(!fvc7::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		b[12] = 0; b[13] = 0; b[14] = 0; b[15] = 0; // typeRange = 0
		CHECK(!fvc7::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		b[16] = 0; b[17] = 0; b[18] = 0; b[19] = 0; // indexRange = 0
		CHECK(!fvc7::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		b[20] = 1; // reserved != 0
		CHECK(!fvc7::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		const uint32_t elemCount = fvc7::getU32(b.data());
		fvc7::writeU32At(b, 0, elemCount + 1); // elemCount does not match bytes
		CHECK(!fvc7::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		fvc7::writeU32At(b, 4, fvc7::getU32(b.data() + 4) + 1); // noteCount too big
		CHECK(!fvc7::decodeShard(b.data(), b.size(), out));
	}
	// A position with the duration sign bit but no duration element after it.
	{
		std::vector<uint8_t> b(fvc7::kShardHeaderBytes + 8, 0);
		fvc7::writeU32At(b, 0, 1); fvc7::writeU32At(b, 4, 1);
		fvc7::writeU32At(b, 8, 1); fvc7::writeU32At(b, 12, 1); fvc7::writeU32At(b, 16, 1);
		const double pos = 1.0;
		const double first = pos, last = pos;
		std::memcpy(b.data() + 24, &first, 8);
		std::memcpy(b.data() + 32, &last, 8);
		uint64_t pbits = fvc7::dblBits(1.0) | fvc7::kPosSignBit;
		std::memcpy(b.data() + fvc7::kShardHeaderBytes, &pbits, 8);
		CHECK(!fvc7::decodeShard(b.data(), b.size(), out));
	}
	// A negative position is not a valid position element.
	{
		std::vector<uint8_t> b(fvc7::kShardHeaderBytes + 8, 0);
		fvc7::writeU32At(b, 0, 1); fvc7::writeU32At(b, 4, 1);
		fvc7::writeU32At(b, 8, 1); fvc7::writeU32At(b, 12, 1); fvc7::writeU32At(b, 16, 1);
		double first = 1.0, last = 1.0;
		std::memcpy(b.data() + 24, &first, 8);
		std::memcpy(b.data() + 32, &last, 8);
		uint64_t pbits = fvc7::dblBits(-1.0);
		std::memcpy(b.data() + fvc7::kShardHeaderBytes, &pbits, 8);
		CHECK(!fvc7::decodeShard(b.data(), b.size(), out));
	}
	// An ID-only tail with no note must not satisfy noteCount.
	{
		std::vector<uint8_t> b(fvc7::kShardHeaderBytes + 8, 0);
		fvc7::writeU32At(b, 0, 1); fvc7::writeU32At(b, 4, 1);
		fvc7::writeU32At(b, 8, 2); fvc7::writeU32At(b, 12, 1); fvc7::writeU32At(b, 16, 1);
		uint64_t id = fvc7::kVarintLaneId;
		std::memcpy(b.data() + fvc7::kShardHeaderBytes, &id, 8);
		CHECK(!fvc7::decodeShard(b.data(), b.size(), out));
	}
}

static void testFileContainer() {
	std::vector<fvc7::Note> notes;
	notes.push_back(mk(2.25, 0.0, 0, 0, 0));   // out of order on purpose
	notes.push_back(mk(0.125, 0.0, 0, 0, 0));
	notes.push_back(mk(1.5, 0.5, 2, 1, 1));
	notes.push_back(mk(0.75, 0.0, 1, 0, 0));
	notes.push_back(mk(0.5, 0.0, 3, 0, 0));
	std::vector<uint8_t> file;
	CHECK(fvc7::encodeFile(notes, file));
	CHECK(file.size() >= fvc7::kHeaderBytes);
	CHECK(std::memcmp(file.data(), "FVC7", 4) == 0);
	// No compression: the file must not carry a zstd frame magic.
	const uint8_t zstdMagic[4] = { 0x28, 0xB5, 0x2F, 0xFD };
	CHECK(std::search(file.begin(), file.end(), zstdMagic, zstdMagic + 4) == file.end());

	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	CHECK(fvc7::parseFile(file.data(), file.size(), shardCount, totalNotes));
	CHECK(shardCount == 3);   // seconds 0, 1, 2
	CHECK(totalNotes == 5);
	CHECK(fvc7::getU64(file.data() + 32) == fvc7::kHeaderBytes + shardCount * fvc7::kDirEntryBytes);

	fvc7::DirEntry e0, e1, e2;
	CHECK(fvc7::dirEntryAt(file.data(), file.size(), 0, e0));
	CHECK(fvc7::dirEntryAt(file.data(), file.size(), 1, e1));
	CHECK(fvc7::dirEntryAt(file.data(), file.size(), 2, e2));
	CHECK(e0.sec == 0 && e0.noteCount == 3 && e0.firstPos == 0.125 && e0.lastPos == 0.75);
	CHECK(e1.sec == 1 && e1.noteCount == 1 && e1.firstPos == 1.5 && e1.lastPos == 1.5);
	CHECK(e2.sec == 2 && e2.noteCount == 1 && e2.firstPos == 2.25 && e2.lastPos == 2.25);
	CHECK(e0.payloadOffset == fvc7::kHeaderBytes + 3 * fvc7::kDirEntryBytes);
	CHECK(e1.payloadOffset == e0.payloadOffset + e0.payloadBytes);
	CHECK(e2.payloadOffset == e1.payloadOffset + e1.payloadBytes);
	CHECK(e2.payloadOffset + e2.payloadBytes == file.size());

	std::vector<fvc7::Note> decoded;
	CHECK(fvc7::decodeFile(file.data(), file.size(), decoded));
	CHECK(decoded.size() == 5);
	std::vector<fvc7::Note> sorted = notes;
	std::stable_sort(sorted.begin(), sorted.end(), [](const fvc7::Note& a, const fvc7::Note& b) { return a.pos < b.pos; });
	for (size_t i = 0; i < sorted.size(); ++i) CHECK(noteEq(decoded[i], sorted[i]));

	// Empty chart file.
	std::vector<fvc7::Note> none;
	std::vector<uint8_t> emptyFile;
	CHECK(fvc7::encodeFile(none, emptyFile));
	CHECK(emptyFile.size() == fvc7::kHeaderBytes);
	CHECK(fvc7::parseFile(emptyFile.data(), emptyFile.size(), shardCount, totalNotes));
	CHECK(shardCount == 0 && totalNotes == 0);
	std::vector<fvc7::Note> noneOut;
	CHECK(fvc7::decodeFile(emptyFile.data(), emptyFile.size(), noneOut));
	CHECK(noneOut.empty());

	// Corrupted container rejected.
	{
		std::vector<uint8_t> bad = file;
		bad[0] = 'X';
		CHECK(!fvc7::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		bad.resize(bad.size() - 1);
		CHECK(!fvc7::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		fvc7::writeU32At(bad, 12, 99); // shardCount lies
		CHECK(!fvc7::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		std::vector<uint8_t> bad = file;
		bad[4] = 9; // version
		CHECK(!fvc7::decodeFile(bad.data(), bad.size(), decoded));
	}
	{
		// A corrupt header claiming billions of notes is rejected by the
		// directory count check before any large reserve happens.
		std::vector<uint8_t> bad = file;
		const uint64_t huge = 0xFFFFFFFFull;
		std::memcpy(bad.data() + 24, &huge, 8);
		CHECK(!fvc7::decodeFile(bad.data(), bad.size(), decoded));
	}
}

static void testSizeReasonable() {
	// A typical 4-key pattern over 8 seconds: alternating lanes 0/1, type 0,
	// indices 0..3 and every 4th note a short hold. The uncompressed FVC7
	// stream must stay close to the 24-byte raw note (no compression used).
	std::vector<fvc7::Note> notes;
	for (int i = 0; i < 2000; ++i) {
		const uint32_t idx = (uint32_t)(i % 4);
		const uint32_t lane = (uint32_t)(idx & 1);
		const double pos = 0.25 * (i / 4) + 0.001 * (i % 4);
		const double dur = (i % 16 == 0) ? 0.125 : 0.0;
		notes.push_back(mk(pos, dur, idx, 0, lane));
	}
	std::vector<uint8_t> file;
	CHECK(fvc7::encodeFile(notes, file));
	std::printf("  [size] 2000-note 4K chart: %llu bytes (%.2f bytes/note)\n",
		(unsigned long long)file.size(), (double)file.size() / (double)notes.size());
	CHECK(file.size() < (size_t)notes.size() * 32u);
	std::vector<fvc7::Note> decoded;
	CHECK(fvc7::decodeFile(file.data(), file.size(), decoded));
	CHECK(decoded.size() == notes.size());
	for (size_t i = 0; i < notes.size(); ++i) CHECK(noteEq(decoded[i], notes[i]));
}

int main() {
	testVarintIds();
	testRoundTripAndReference();
	testRangeWrapAndSignBit();
	testRangeFromActualValues();
	testCorruptionRejected();
	testFileContainer();
	testSizeReasonable();
	std::printf("test_chart_format: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
