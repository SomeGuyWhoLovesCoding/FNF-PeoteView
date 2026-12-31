#include "include/chart_format.h"

#include <cstddef>

namespace fvc8 {

uint32_t getU32(const uint8_t* p) {
	uint32_t v = 0;
	std::memcpy(&v, p, 4);
	return v;
}
uint64_t getU64(const uint8_t* p) {
	uint64_t v = 0;
	std::memcpy(&v, p, 8);
	return v;
}
double getF64(const uint8_t* p) {
	double d = 0.0;
	std::memcpy(&d, p, 8);
	return d;
}

struct ParsedShard {
	int64_t sec = 0;
	uint64_t noteCount = 0;
	uint64_t offset = 0;
	uint64_t bytes = 0;
};

struct ParsedFile {
	uint64_t noteCount = 0;
	std::vector<ParsedShard> shards;
};

static bool parseFileInternal(const uint8_t* data, size_t size, ParsedFile& pf) {
	pf = ParsedFile();
	if (!data || size < (size_t)kHeaderBytes) return false;
	if (std::memcmp(data, kMagic, 4) != 0) return false;
	if (getU32(data + kHeaderVersionOffset) != kVersion) return false;
	if (getU64(data + kHeaderTotalBytesOffset) != (uint64_t)size) return false;
	const uint64_t noteCount = getU64(data + kHeaderNoteCountOffset);
	const uint64_t shardCount = getU64(data + kHeaderShardCountOffset);
	const uint64_t tableOff = getU64(data + kHeaderShardTableOffset);
	if (noteCount == 0) {
		if (shardCount != 0 || tableOff != (uint64_t)kHeaderBytes) return false;
		if (size != (size_t)kHeaderBytes) return false;
		pf.noteCount = 0;
		return true;
	}
	if (shardCount == 0 || shardCount > 0xFFFFFFFFull) return false;
	if (tableOff < (uint64_t)kHeaderBytes || tableOff > (uint64_t)size) return false;
	if (shardCount > ((uint64_t)size - tableOff) / (uint64_t)kShardEntryBytes) return false;
	const uint64_t tableBytes = shardCount * (uint64_t)kShardEntryBytes;
	const uint64_t tableEnd = tableOff + tableBytes;
	uint64_t expectOff = tableEnd;
	uint64_t expectedNotes = 0;
	int64_t prevSec = -1;
	bool havePrev = false;
	pf.shards.reserve((size_t)shardCount);
	for (uint64_t si = 0; si < shardCount; ++si) {
		const size_t entryAt = (size_t)tableOff + (size_t)si * kShardEntryBytes;
		const uint64_t shOff = getU64(data + entryAt);
		const uint64_t shBytes = getU64(data + entryAt + 8);
		if (shOff != expectOff) return false;
		if (shBytes < (uint64_t)kShardHeaderBytes || shBytes > (uint64_t)size - shOff) return false;
		const uint64_t count = getU64(data + shOff + 8);
		if (count == 0 || count > 0xFFFFFFFFull) return false;
		if (shBytes != (uint64_t)kShardHeaderBytes + count * (uint64_t)kNoteBytes) return false;
		const int64_t sec = (int64_t)getU64(data + shOff + 0);
		if (sec < 0) return false;
		if (havePrev && sec <= prevSec) return false;
		havePrev = true;
		prevSec = sec;
		if (count > 0xFFFFFFFFFFFFFFFFull - expectedNotes) return false;
		expectedNotes += count;
		const uint8_t* const p = data + shOff + kShardHeaderBytes;
		double prevMs = 0.0;
		bool havePos = false;
		for (uint64_t i = 0; i < count; ++i) {
			const uint8_t* const r = p + (size_t)i * kNoteBytes;
			const uint64_t posBits = getU64(r + 0);
			const uint64_t durBits = getU64(r + 8);
			if (posBits >= 0x7FF0000000000000ull) return false;
			if (durBits >= 0x7FF0000000000000ull) return false;
			const double ms = bitsDbl(posBits);
			if (!(ms >= 0.0) || !std::isfinite(ms)) return false;
			const double sd = std::floor(ms / 1000.0);
			if (!(sd >= 0.0) || sd > (double)kMaxExactSecond) return false;
			if ((int64_t)sd != sec) return false;
			if (havePos && ms < prevMs) return false;
			prevMs = ms;
			havePos = true;
			const double dur = bitsDbl(durBits);
			if (!(dur >= 0.0) || !std::isfinite(dur)) return false;
			const uint32_t idx = getU32(r + 16);
			if (idx == 0xFFFFFFFFu) return false;
			const uint32_t kindLo = getU32(r + 20);
			if ((kindLo >> 8) > kMaxType || (kindLo & 0xFFu) > kMaxLane) return false;
		}
		ParsedShard ps;
		ps.sec = sec;
		ps.noteCount = count;
		ps.offset = shOff;
		ps.bytes = shBytes;
		pf.shards.push_back(ps);
		expectOff += shBytes;
	}
	if (expectOff != (uint64_t)size) return false;
	if (expectedNotes != noteCount) return false;
	pf.noteCount = noteCount;
	return true;
}

bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	if (pf.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	out.reserve((size_t)pf.noteCount);
	for (const ParsedShard& ps : pf.shards) {
		const uint8_t* const p = data + ps.offset + kShardHeaderBytes;
		for (uint64_t i = 0; i < ps.noteCount; ++i) {
			const uint8_t* const r = p + (size_t)i * kNoteBytes;
			Note n;
			n.pos = bitsDbl(getU64(r + 0)) / 1000.0;
			n.dur = bitsDbl(getU64(r + 8));
			n.idx = getU32(r + 16);
			n.kindLo = getU32(r + 20);
			out.push_back(n);
		}
	}
	return (uint64_t)out.size() == pf.noteCount;
}

bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, uint64_t& noteCount) {
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	if (pf.shards.size() > 0xFFFFFFFFull) return false;
	shardCount = (uint32_t)pf.shards.size();
	noteCount = pf.noteCount;
	return true;
}

}
