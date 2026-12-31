#include "include/chart_format.h"

#include <cstddef>

namespace fvc8 {

static inline void writeU32At(std::vector<uint8_t>& o, size_t at, uint32_t v) {
	std::memcpy(o.data() + at, &v, 4);
}
static inline void writeU64At(std::vector<uint8_t>& o, size_t at, uint64_t v) {
	std::memcpy(o.data() + at, &v, 8);
}

static void sortByPos(std::vector<Note>& notes) {
	for (size_t i = 1; i < notes.size(); ++i) {
		if (notes[i].pos < notes[i - 1].pos) {
			std::stable_sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
			return;
		}
	}
}

static bool secondOfPos(double pos, uint64_t& sec) {
	const double ms = normPos(pos) * 1000.0;
	if (!std::isfinite(ms)) return false;
	const double sd = std::floor(ms / 1000.0);
	if (!(sd >= 0.0) || sd > (double)kMaxExactSecond) return false;
	sec = (uint64_t)sd;
	return true;
}

static bool writeShard(std::vector<uint8_t>& out, const std::vector<Note>& notes,
		size_t begin, size_t end, uint64_t sec) {
	const uint64_t count = (uint64_t)(end - begin);
	if (count == 0 || count > 0xFFFFFFFFull) return false;
	const uint64_t bytes = (uint64_t)kShardHeaderBytes + count * (uint64_t)kNoteBytes;
	if (bytes > (uint64_t)SIZE_MAX || bytes > (uint64_t)SIZE_MAX - (uint64_t)out.size()) return false;
	const size_t off = out.size();
	out.resize(off + (size_t)bytes);
	uint8_t* const p = out.data() + off;
	std::memcpy(p + 0, &sec, 8);
	std::memcpy(p + 8, &count, 8);
	uint8_t* q = p + kShardHeaderBytes;
	for (size_t i = begin; i < end; ++i) {
		const double posMs = notes[i].pos * 1000.0;
		const uint64_t posBits = dblBits(posMs);
		const uint64_t durBits = dblBits(notes[i].dur);
		std::memcpy(q + 0, &posBits, 8);
		std::memcpy(q + 8, &durBits, 8);
		std::memcpy(q + 16, &notes[i].idx, 4);
		std::memcpy(q + 20, &notes[i].kindLo, 4);
		q += kNoteBytes;
	}
	return true;
}

bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out) {
	out.clear();
	std::vector<Note> notes;
	notes.reserve(in.size());
	for (Note n : in) {
		n.pos = normPos(n.pos);
		n.dur = normDur(n.dur);
		if (n.idx == 0xFFFFFFFFu) return false;
		uint64_t sec = 0;
		if (!secondOfPos(n.pos, sec)) return false;
		notes.push_back(n);
	}
	sortByPos(notes);

	struct ShardRange {
		uint64_t sec = 0;
		size_t begin = 0;
		size_t end = 0;
	};
	std::vector<ShardRange> shards;
	for (size_t i = 0; i < notes.size(); ++i) {
		uint64_t sec = 0;
		if (!secondOfPos(notes[i].pos, sec)) return false;
		if (shards.empty() || shards.back().sec != sec) {
			ShardRange sr;
			sr.sec = sec;
			sr.begin = i;
			sr.end = i + 1;
			shards.push_back(sr);
		} else {
			shards.back().end = i + 1;
		}
		if (shards.size() > 0xFFFFFFFFull) return false;
	}

	const uint64_t shardCount = (uint64_t)shards.size();
	if (shardCount > 0 && shardCount > (uint64_t)SIZE_MAX / kShardEntryBytes) return false;
	const uint64_t tableBytes = shardCount * (uint64_t)kShardEntryBytes;
	const uint64_t tableOff = (uint64_t)kHeaderBytes;
	if (tableBytes > (uint64_t)SIZE_MAX - (uint64_t)kHeaderBytes) return false;
	out.assign((size_t)(kHeaderBytes + tableBytes), 0u);

	for (size_t si = 0; si < shards.size(); ++si) {
		const ShardRange& sr = shards[si];
		const uint64_t shardOff = (uint64_t)out.size();
		if (!writeShard(out, notes, sr.begin, sr.end, sr.sec)) {
			out.clear();
			return false;
		}
		const uint64_t shardBytes = (uint64_t)out.size() - shardOff;
		const size_t entryAt = (size_t)tableOff + si * kShardEntryBytes;
		writeU64At(out, entryAt, shardOff);
		writeU64At(out, entryAt + 8, shardBytes);
	}

	std::memcpy(out.data(), kMagic, 4);
	writeU32At(out, kHeaderVersionOffset, kVersion);
	writeU64At(out, kHeaderTotalBytesOffset, (uint64_t)out.size());
	writeU64At(out, kHeaderNoteCountOffset, (uint64_t)notes.size());
	writeU64At(out, kHeaderShardCountOffset, shardCount);
	writeU64At(out, kHeaderShardTableOffset, tableOff);
	return true;
}

}
