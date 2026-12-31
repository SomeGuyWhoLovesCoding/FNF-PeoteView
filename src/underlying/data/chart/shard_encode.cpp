#include "include/chart_format.h"

#include <cstddef>

namespace fvc8 {

static inline void putU32(std::vector<uint8_t>& o, size_t at, uint32_t v) {
	std::memcpy(o.data() + at, &v, 4);
}
static inline void putU64(std::vector<uint8_t>& o, size_t at, uint64_t v) {
	std::memcpy(o.data() + at, &v, 8);
}

struct Leaf {
	uint32_t lane = 0;
	uint32_t type = 0;
	uint32_t idx = 0;
};

static bool leafLess(const Leaf& a, const Leaf& b) {
	if (a.lane != b.lane) return a.lane < b.lane;
	if (a.type != b.type) return a.type < b.type;
	return a.idx < b.idx;
}
static bool noteKeyLess(const Note& a, const Note& b) {
	if (a.lane() != b.lane()) return a.lane() < b.lane();
	if (a.type() != b.type()) return a.type() < b.type();
	return a.idx < b.idx;
}
static Leaf leafOf(const Note& n) {
	Leaf k;
	k.lane = n.lane();
	k.type = n.type();
	k.idx = n.idx;
	return k;
}

static bool posMsToSecond(double pos, uint64_t& sec) {
	const double ms = normPos(pos) * 1000.0;
	if (!std::isfinite(ms)) return false;
	const double sd = std::floor(ms / 1000.0);
	if (!(sd >= 0.0) || sd > (double)kMaxExactIndex) return false;
	sec = (uint64_t)sd;
	return true;
}

static bool appendBytes(std::vector<uint8_t>& out, uint64_t bytes, uint64_t& off) {
	if (bytes > (uint64_t)SIZE_MAX || bytes > (uint64_t)SIZE_MAX - (uint64_t)out.size()) return false;
	off = (uint64_t)out.size();
	out.resize(out.size() + (size_t)bytes, 0u);
	return true;
}

static bool writeShard(std::vector<uint8_t>& out, const std::vector<Note>& notes,
		const std::vector<uint32_t>& noteLeaf, size_t begin, size_t end,
		uint64_t sec, uint32_t leafBytes) {
	const uint64_t count = (uint64_t)(end - begin);
	if (count == 0 || count > 0xFFFFFFFFull) return false;
	uint64_t durCount = 0;
	for (size_t i = begin; i < end; ++i)
		if (dblBits(notes[i].dur) != 0ull) ++durCount;
	const bool hasDur = durCount > 0;
	const uint64_t total = shardPayloadBytes(count, durCount, hasDur, leafBytes);
	uint64_t off = 0;
	if (!appendBytes(out, total, off)) return false;
	uint8_t* const p = out.data() + (size_t)off;
	std::memcpy(p + 0, &sec, 8);
	std::memcpy(p + 8, &count, 8);
	const uint64_t hasWord = hasDur ? 1ull : 0ull;
	std::memcpy(p + 16, &hasWord, 8);
	const uint64_t leafWord = (uint64_t)leafBytes;
	std::memcpy(p + 24, &leafWord, 8);
	uint8_t* q = p + kShardHeaderBytes;
	for (size_t i = begin; i < end; ++i) {
		const uint32_t id = noteLeaf[i];
		for (uint32_t b = 0; b < leafBytes; ++b)
			q[b] = (uint8_t)((id >> (8u * b)) & 0xFFu);
		q += leafBytes;
	}
	for (size_t i = begin; i < end; ++i) {
		const uint64_t bits = dblBits(notes[i].pos * 1000.0);
		std::memcpy(q, &bits, 8);
		q += 8;
	}
	if (hasDur) {
		for (size_t i = begin; i < end; ++i) {
			if (dblBits(notes[i].dur) == 0ull) continue;
			const uint64_t bits = dblBits(notes[i].dur);
			std::memcpy(q, &bits, 8);
			q += 8;
		}
		const uint64_t bitBytes = (count + 7u) / 8u;
		uint8_t* const bits = q;
		std::memset(bits, 0, (size_t)bitBytes);
		for (size_t i = begin; i < end; ++i) {
			if (dblBits(notes[i].dur) == 0ull) continue;
			const size_t local = i - begin;
			bits[local >> 3] |= (uint8_t)(1u << (local & 7u));
		}
		q += bitBytes;
	}
	return (uint64_t)(q - p) == total;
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
		if (!posMsToSecond(n.pos, sec)) return false;
		notes.push_back(n);
	}
	if (notes.size() > 0xFFFFFFFFull) return false;
	std::stable_sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) {
		return a.pos < b.pos;
	});

	std::vector<Leaf> leaves;
	leaves.reserve(notes.size());
	{
		std::vector<Note> keyed = notes;
		std::stable_sort(keyed.begin(), keyed.end(), noteKeyLess);
		for (const Note& n : keyed) {
			const Leaf k = leafOf(n);
			if (leaves.empty() || leafLess(leaves.back(), k)) leaves.push_back(k);
		}
	}
	if (leaves.empty() && !notes.empty()) return false;
	if (leaves.size() > 0xFFFFFFFFull) return false;
	const uint32_t leafBytes = leafIdBytesForCount((uint64_t)leaves.size());
	std::vector<uint32_t> noteLeaf(notes.size(), 0u);
	for (size_t i = 0; i < notes.size(); ++i) {
		const Leaf k = leafOf(notes[i]);
		size_t lo = 0, hi = leaves.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (leafLess(leaves[mid], k)) lo = mid + 1;
			else hi = mid;
		}
		if (lo >= leaves.size() || leafLess(k, leaves[lo])) return false;
		noteLeaf[i] = (uint32_t)lo;
	}

	struct ShardRange {
		uint64_t sec = 0;
		size_t begin = 0;
		size_t end = 0;
	};
	std::vector<ShardRange> shards;
	for (size_t i = 0; i < notes.size(); ++i) {
		uint64_t sec = 0;
		if (!posMsToSecond(notes[i].pos, sec)) return false;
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

	out.assign((size_t)kHeaderBytes, 0u);
	uint64_t laneRoot = 0;
	uint64_t shardTableOff = 0;
	if (!notes.empty()) {
		std::vector<size_t> typeBegin;
		std::vector<size_t> typeEnd;
		std::vector<uint32_t> typeVal;
		for (size_t i = 0; i < leaves.size();) {
			size_t j = i + 1;
			while (j < leaves.size() && leaves[j].lane == leaves[i].lane && leaves[j].type == leaves[i].type) ++j;
			typeBegin.push_back(i);
			typeEnd.push_back(j);
			typeVal.push_back(leaves[i].type);
			i = j;
		}
		std::vector<size_t> laneBegin;
		std::vector<size_t> laneEnd;
		std::vector<uint32_t> laneVal;
		for (size_t i = 0; i < typeBegin.size();) {
			const uint32_t lane = leaves[typeBegin[i]].lane;
			size_t j = i + 1;
			while (j < typeBegin.size() && leaves[typeBegin[j]].lane == lane) ++j;
			laneBegin.push_back(i);
			laneEnd.push_back(j);
			laneVal.push_back(lane);
			i = j;
		}

		uint64_t laneTableOff = 0;
		if (!appendBytes(out, (uint64_t)kTableHeaderBytes + (uint64_t)laneVal.size() * kLaneEntryBytes, laneTableOff))
			return false;
		laneRoot = laneTableOff;
		putU64(out, (size_t)laneTableOff, (uint64_t)laneVal.size());
		for (size_t li = 0; li < laneVal.size(); ++li) {
			uint64_t typeTableOff = 0;
			const size_t typeCount = laneEnd[li] - laneBegin[li];
			if (!appendBytes(out, (uint64_t)kTableHeaderBytes + (uint64_t)typeCount * kTypeEntryBytes, typeTableOff))
				return false;
			const size_t at = (size_t)laneTableOff + kTableHeaderBytes + li * kLaneEntryBytes;
			putU32(out, at, laneVal[li]);
			putU32(out, at + 4, 0u);
			putU64(out, at + 8, typeTableOff);
			putU64(out, (size_t)typeTableOff, (uint64_t)typeCount);
			for (size_t ti = 0; ti < typeCount; ++ti) {
				const size_t tindex = laneBegin[li] + ti;
				uint64_t indexTableOff = 0;
				const size_t indexCount = typeEnd[tindex] - typeBegin[tindex];
				if (!appendBytes(out, (uint64_t)kTableHeaderBytes + (uint64_t)indexCount * kIndexEntryBytes, indexTableOff))
					return false;
				const size_t tat = (size_t)typeTableOff + kTableHeaderBytes + ti * kTypeEntryBytes;
				putU32(out, tat, typeVal[tindex]);
				putU32(out, tat + 4, 0u);
				putU64(out, tat + 8, indexTableOff);
				putU64(out, (size_t)indexTableOff, (uint64_t)indexCount);
				for (size_t ii = 0; ii < indexCount; ++ii) {
					const size_t gi = typeBegin[tindex] + ii;
					const size_t iat = (size_t)indexTableOff + kTableHeaderBytes + ii * kIndexEntryBytes;
					putU32(out, iat, leaves[gi].idx);
					putU32(out, iat + 4, (uint32_t)gi);
					putU64(out, iat + 8, 0ull);
				}
			}
		}

		if (!appendBytes(out, (uint64_t)shards.size() * kShardEntryBytes, shardTableOff)) return false;
		for (size_t si = 0; si < shards.size(); ++si) {
			const ShardRange& sr = shards[si];
			const uint64_t shardOff = (uint64_t)out.size();
			if (!writeShard(out, notes, noteLeaf, sr.begin, sr.end, sr.sec, leafBytes)) return false;
			const uint64_t shardBytes = (uint64_t)out.size() - shardOff;
			const size_t at = (size_t)shardTableOff + si * kShardEntryBytes;
			putU64(out, at, shardOff);
			putU64(out, at + 8, shardBytes);
		}
	}

	const uint16_t ver = kVersion;
	const uint16_t hb = (uint16_t)kHeaderBytes;
	std::memcpy(out.data(), kMagic, 16);
	std::memcpy(out.data() + kHeaderVersionOffset, &ver, 2);
	std::memcpy(out.data() + kHeaderHeaderBytesOffset, &hb, 2);
	putU32(out, kHeaderFlagsOffset, 0u);
	putU64(out, kHeaderTotalBytesOffset, (uint64_t)out.size());
	putU64(out, kHeaderTotalNotesLoOffset, (uint64_t)notes.size());
	putU64(out, kHeaderTotalNotesHiOffset, 0ull);
	putU64(out, kHeaderRegularNotesOffset, (uint64_t)notes.size());
	putU64(out, kHeaderShardCountOffset, (uint64_t)shards.size());
	putU64(out, kHeaderLaneRootOffset, laneRoot);
	putU64(out, kHeaderSpamOffset, 0ull);
	putU64(out, kHeaderSpamCountOffset, 0ull);
	putU64(out, kHeaderShardTableOffset, shardTableOff);
	return true;
}

}
