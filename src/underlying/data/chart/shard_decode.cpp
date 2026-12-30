#include "include/chart_format.h"
#include "include/legacy_v12_decode.h"
#include "include/legacy_v11_decode.h"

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

static inline uint16_t readU16(const uint8_t* p) {
	uint16_t v = 0;
	std::memcpy(&v, p, 2);
	return v;
}
static inline uint32_t readLeafId(const uint8_t* p, uint32_t bytes) {
	if (bytes == 1u) return (uint32_t)p[0];
	if (bytes == 2u) return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool parseShardPayload(const uint8_t* p, uint64_t bytes, ShardStats& st,
		double& firstMs, double& lastMs) {
	st = ShardStats();
	if (!p || bytes < kShardHeaderBytes) return false;
	const uint64_t sec = getU64(p + 0);
	if (sec > (uint64_t)kMaxExactIndex) return false;
	const uint64_t noteCount = getU64(p + 8);
	if (noteCount == 0 || noteCount > 0xFFFFFFFFull) return false;
	const uint64_t hasRaw = getU64(p + 16);
	if (hasRaw > 1ull) return false;
	const bool hasDur = hasRaw == 1ull;
	const uint64_t leafRaw = getU64(p + 24);
	if (leafRaw != 1ull && leafRaw != 2ull && leafRaw != 4ull) return false;
	const uint32_t leafBytes = (uint32_t)leafRaw;
	const uint64_t leafRegion = noteCount * (uint64_t)leafBytes;
	if (leafRegion > (uint64_t)SIZE_MAX || leafRegion > bytes - (uint64_t)kShardHeaderBytes) return false;
	const uint64_t posStart = (uint64_t)kShardHeaderBytes + leafRegion;
	const uint64_t posBytes = noteCount * 8ull;
	if (posBytes > bytes - posStart) return false;
	const uint64_t dataEnd = posStart + posBytes;
	uint64_t durCount = 0;
	const uint8_t* bits = nullptr;
	if (!hasDur) {
		if (bytes != dataEnd) return false;
	} else {
		const uint64_t bitBytes = (noteCount + 7ull) / 8ull;
		if (bytes < dataEnd + bitBytes) return false;
		const uint64_t durBytes = bytes - dataEnd - bitBytes;
		if ((durBytes % 8ull) != 0ull) return false;
		durCount = durBytes / 8ull;
		if (durCount == 0 || durCount > noteCount) return false;
		bits = p + bytes - bitBytes;
		uint64_t ones = 0;
		for (uint64_t i = 0; i < noteCount; ++i) {
			if ((bits[i >> 3] >> (i & 7u)) & 1u) ++ones;
		}
		for (uint64_t i = noteCount; i < bitBytes * 8ull; ++i) {
			if ((bits[i >> 3] >> (i & 7u)) & 1u) return false;
		}
		if (ones != durCount) return false;
		const uint8_t* durPtr = p + dataEnd;
		for (uint64_t i = 0; i < durCount; ++i) {
			const uint64_t db = getU64(durPtr + i * 8ull);
			if (db == 0ull || db >= 0x7FF0000000000000ull) return false;
		}
	}
	const uint8_t* posPtr = p + posStart;
	double prev = 0.0;
	bool havePrev = false;
	double first = 0.0, last = 0.0;
	for (uint64_t i = 0; i < noteCount; ++i) {
		const uint64_t pb = getU64(posPtr + i * 8ull);
		if (pb >= 0x7FF0000000000000ull) return false;
		const double ms = bitsDbl(pb);
		if (!(ms >= 0.0) || !std::isfinite(ms)) return false;
		const double sd = std::floor(ms / 1000.0);
		if (!(sd >= 0.0) || !(sd <= (double)kMaxExactIndex)) return false;
		if ((uint64_t)sd != sec) return false;
		if (havePrev && ms < prev) return false;
		if (i == 0) first = ms;
		last = ms;
		prev = ms;
		havePrev = true;
	}
	st.sec = (int64_t)sec;
	st.noteCount = noteCount;
	st.durationCount = hasDur ? durCount : 0ull;
	st.hasDurations = hasDur;
	st.firstPosMs = first;
	st.lastPosMs = last;
	st.leafIdBytes = leafBytes;
	firstMs = first;
	lastMs = last;
	return true;
}

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st);

struct ParsedLeaf {
	uint32_t lane = 0;
	uint32_t type = 0;
	uint32_t index = 0;
};

struct ParsedShard {
	uint64_t offset = 0;
	uint64_t bytes = 0;
	ShardStats st;
	double firstPosMs = 0.0;
	double lastPosMs = 0.0;
};

struct ParsedFile {
	U128 totalNotes;
	uint64_t regularNotes = 0;
	uint64_t laneRootOffset = 0;
	uint64_t spamOffset = 0;
	uint64_t spamCount = 0;
	std::vector<ParsedLeaf> leaves;
	std::vector<ParsedShard> shards;
	std::vector<SpamTrack> spam;
};

static bool parseFileInternal(const uint8_t* data, size_t size, ParsedFile& pf) {
	pf = ParsedFile();
	if (!data || size < kHeaderBytes) return false;
	if (std::memcmp(data, kMagic, 16) != 0) return false;
	if (readU16(data + kHeaderVersionOffset) != kVersion) return false;
	if (readU16(data + kHeaderHeaderBytesOffset) != (uint16_t)kHeaderBytes) return false;
	if (getU32(data + kHeaderFlagsOffset) != 0u) return false;
	const uint64_t totalBytes = getU64(data + kHeaderTotalBytesOffset);
	if (totalBytes != (uint64_t)size) return false;
	const U128 totalNotes(getU64(data + kHeaderTotalNotesLoOffset),
		getU64(data + kHeaderTotalNotesHiOffset));
	const uint64_t regularNotes = getU64(data + kHeaderRegularNotesOffset);
	const uint64_t headerShardCount = getU64(data + kHeaderShardCountOffset);
	const uint64_t laneRoot = getU64(data + kHeaderLaneRootOffset);
	const uint64_t spamOff = getU64(data + kHeaderSpamOffset);
	const uint64_t spamCount = getU64(data + kHeaderSpamCountOffset);
	const uint64_t shardTableOff = getU64(data + kHeaderShardTableOffset);

	std::vector<std::pair<uint64_t, uint64_t>> ranges;
	ranges.reserve(64);
	ranges.push_back({ 0ull, (uint64_t)kHeaderBytes });
	auto addRange = [&](uint64_t off, uint64_t len) -> bool {
		if (off < (uint64_t)kHeaderBytes || off > (uint64_t)size) return false;
		if (len > (uint64_t)size - off) return false;
		ranges.push_back({ off, off + len });
		return true;
	};
	auto readTableCount = [&](uint64_t off, uint64_t& count, uint64_t& tableBytes,
			uint32_t entryBytes) -> bool {
		if (off < (uint64_t)kHeaderBytes || off > (uint64_t)size) return false;
		if ((uint64_t)size - off < (uint64_t)kTableHeaderBytes) return false;
		count = getU64(data + off);
		if (count == 0) return false;
		const uint64_t avail = (uint64_t)size - off - (uint64_t)kTableHeaderBytes;
		if (count > avail / (uint64_t)entryBytes) return false;
		tableBytes = (uint64_t)kTableHeaderBytes + count * (uint64_t)entryBytes;
		return addRange(off, tableBytes);
	};

	uint64_t regularTotal = 0;
	if (regularNotes == 0) {
		if (laneRoot != 0 || headerShardCount != 0 || shardTableOff != 0) return false;
	} else {
		if (laneRoot == 0 || shardTableOff == 0 || headerShardCount == 0) return false;
		if (headerShardCount > 0xFFFFFFFFull) return false;
		uint64_t laneCount = 0, laneBytes = 0;
		if (!readTableCount(laneRoot, laneCount, laneBytes, kLaneEntryBytes)) return false;
		if (laneCount > (uint64_t)kMaxLane + 1ull) return false;
		uint32_t prevLane = 0;
		uint64_t expectedLeafId = 0;
		for (uint64_t li = 0; li < laneCount; ++li) {
			const size_t p = (size_t)laneRoot + kTableHeaderBytes + (size_t)li * kLaneEntryBytes;
			const uint32_t laneVal = getU32(data + p);
			if (getU32(data + p + 4) != 0u) return false;
			const uint64_t typeOff = getU64(data + p + 8);
			if (laneVal > kMaxLane) return false;
			if (li > 0 && laneVal <= prevLane) return false;
			prevLane = laneVal;
			uint64_t typeCount = 0, typeBytes = 0;
			if (!readTableCount(typeOff, typeCount, typeBytes, kTypeEntryBytes)) return false;
			if (typeCount > (uint64_t)kMaxType + 1ull) return false;
			uint32_t prevType = 0;
			for (uint64_t ti = 0; ti < typeCount; ++ti) {
				const size_t tp = (size_t)typeOff + kTableHeaderBytes + (size_t)ti * kTypeEntryBytes;
				const uint32_t typeVal = getU32(data + tp);
				if (getU32(data + tp + 4) != 0u) return false;
				const uint64_t indexOff = getU64(data + tp + 8);
				if (typeVal > kMaxType) return false;
				if (ti > 0 && typeVal <= prevType) return false;
				prevType = typeVal;
				uint64_t indexCount = 0, indexBytes = 0;
				if (!readTableCount(indexOff, indexCount, indexBytes, kIndexEntryBytes)) return false;
				uint32_t prevIdx = 0;
				for (uint64_t ii = 0; ii < indexCount; ++ii) {
					const size_t ip = (size_t)indexOff + kTableHeaderBytes + (size_t)ii * kIndexEntryBytes;
					const uint32_t idxVal = getU32(data + ip);
					const uint32_t leafId = getU32(data + ip + 4);
					const uint64_t reserved = getU64(data + ip + 8);
					if (reserved != 0ull) return false;
					if (idxVal == 0xFFFFFFFFu) return false;
					if (ii > 0 && idxVal <= prevIdx) return false;
					prevIdx = idxVal;
					if ((uint64_t)leafId != expectedLeafId) return false;
					if (expectedLeafId > 0xFFFFFFFFull) return false;
					ParsedLeaf leaf;
					leaf.lane = laneVal;
					leaf.type = typeVal;
					leaf.index = idxVal;
					pf.leaves.push_back(leaf);
					++expectedLeafId;
				}
			}
		}
		if (pf.leaves.empty()) return false;
		const uint32_t leafWidth = leafIdBytesForCount((uint64_t)pf.leaves.size());
		const uint64_t tableBytes = headerShardCount * (uint64_t)kShardEntryBytes;
		if (tableBytes / (uint64_t)kShardEntryBytes != headerShardCount) return false;
		if (!addRange(shardTableOff, tableBytes)) return false;
		for (uint64_t si = 0; si < headerShardCount; ++si) {
			const size_t sp = (size_t)shardTableOff + (size_t)si * kShardEntryBytes;
			const uint64_t shOff = getU64(data + sp);
			const uint64_t shBytes = getU64(data + sp + 8);
			if (shBytes < (uint64_t)kShardHeaderBytes) return false;
			if (!addRange(shOff, shBytes)) return false;
			ParsedShard ps;
			ps.offset = shOff;
			ps.bytes = shBytes;
			if (!parseShardPayload(data + shOff, shBytes, ps.st, ps.firstPosMs, ps.lastPosMs))
				return false;
			if (ps.st.leafIdBytes != leafWidth) return false;
			const uint8_t* leafPtr = data + shOff + kShardHeaderBytes;
			for (uint64_t i = 0; i < ps.st.noteCount; ++i) {
				const uint32_t leafId = readLeafId(leafPtr + i * leafWidth, leafWidth);
				if ((uint64_t)leafId >= (uint64_t)pf.leaves.size()) return false;
			}
			if (!pf.shards.empty() && ps.st.sec <= pf.shards.back().st.sec) return false;
			if (ps.st.noteCount > regularNotes - regularTotal) return false;
			regularTotal += ps.st.noteCount;
			pf.shards.push_back(ps);
		}
		if (regularTotal != regularNotes) return false;
		if (pf.shards.size() != headerShardCount) return false;
	}

	U128 spamNotes;
	if (spamCount == 0) {
		if (spamOff != 0) return false;
	} else {
		if (spamOff < (uint64_t)kHeaderBytes || spamOff > (uint64_t)size) return false;
		const uint64_t avail = (uint64_t)size - spamOff;
		if (spamCount > avail / (uint64_t)kSpamTrackStructBytes) return false;
		const uint64_t spamBytes = spamCount * (uint64_t)kSpamTrackStructBytes;
		if (!addRange(spamOff, spamBytes)) return false;
		if (spamCount > (uint64_t)SIZE_MAX / sizeof(SpamTrack)) return false;
		pf.spam.reserve((size_t)spamCount);
		for (uint64_t i = 0; i < spamCount; ++i) {
			const uint8_t* p = data + (size_t)spamOff + (size_t)i * kSpamTrackStructBytes;
			SpamTrack t;
			t.basePos = bitsDbl(getU64(p + 0));
			t.step = bitsDbl(getU64(p + 8));
			t.dur = bitsDbl(getU64(p + 16));
			t.count = getU64(p + 24);
			spamTrackSetKindWord(t, getU64(p + 32));
			if (!spamTrackValid(t, false)) return false;
			spamNotes += U128(t.count);
			pf.spam.push_back(t);
		}
		if (!spamTrackArrayOrderOk(pf.spam.data(), pf.spam.size(), false)) return false;
	}
	if (U128(regularNotes) + spamNotes != totalNotes) return false;

	std::sort(ranges.begin(), ranges.end(), [](const std::pair<uint64_t, uint64_t>& a,
			const std::pair<uint64_t, uint64_t>& b) { return a.first < b.first; });
	uint64_t expect = 0;
	for (const auto& r : ranges) {
		if (r.first != expect) return false;
		expect = r.second;
	}
	if (expect != (uint64_t)size) return false;

	pf.totalNotes = totalNotes;
	pf.regularNotes = regularNotes;
	pf.laneRootOffset = laneRoot;
	pf.spamOffset = spamOff;
	pf.spamCount = spamCount;
	return true;
}

static bool hasSameColumnInterior(const std::vector<Note>& notes, const std::vector<SpamTrack>& tracks) {
	for (const SpamTrack& t : tracks) {
		for (const Note& n : notes) {
			if (spamTrackInteriorSameColumn(t, n.pos, n.idx, n.lane())) return true;
		}
	}
	return false;
}

static bool decodeShardNotes(const uint8_t* data, const ParsedFile& pf, const ParsedShard& ps,
		std::vector<Note>& out) {
	const uint8_t* const p = data + ps.offset;
	const uint64_t bytes = ps.bytes;
	const uint64_t n = ps.st.noteCount;
	if (n == 0 || n > 0xFFFFFFFFull) return false;
	const uint32_t leafBytes = ps.st.leafIdBytes;
	const bool hasDur = ps.st.hasDurations;
	const uint64_t bitBytes = (n + 7ull) / 8ull;
	const uint8_t* const leafPtr = p + kShardHeaderBytes;
	const uint8_t* const posPtr = leafPtr + (size_t)n * leafBytes;
	const uint8_t* const durPtr = posPtr + (size_t)n * 8u;
	const uint8_t* const bits = hasDur ? p + bytes - bitBytes : nullptr;
	const size_t base = out.size();
	if (n > (uint64_t)(SIZE_MAX - base) / sizeof(Note)) return false;
	out.resize(base + (size_t)n);
	uint64_t durAt = 0;
	for (uint64_t i = 0; i < n; ++i) {
		const uint32_t leafId = readLeafId(leafPtr + i * leafBytes, leafBytes);
		if ((uint64_t)leafId >= (uint64_t)pf.leaves.size()) return false;
		const ParsedLeaf& leaf = pf.leaves[leafId];
		Note& note = out[base + (size_t)i];
		note.pos = getF64(posPtr + i * 8ull) / 1000.0;
		if (hasDur && ((bits[i >> 3] >> (i & 7u)) & 1u)) {
			note.dur = getF64(durPtr + durAt * 8ull);
			++durAt;
		} else {
			note.dur = 0.0;
		}
		note.idx = leaf.index;
		note.kindLo = ((leaf.type & kMaxType) << 8) | (leaf.lane & kMaxLane);
	}
	return durAt == ps.st.durationCount;
}

static bool decodeCurrentCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks) {
	notes.clear();
	tracks.clear();
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	if (pf.regularNotes > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	notes.reserve((size_t)pf.regularNotes);
	for (size_t s = 0; s < pf.shards.size(); ++s) {
		if (!decodeShardNotes(data, pf, pf.shards[s], notes)) {
			notes.clear();
			return false;
		}
	}
	if ((uint64_t)notes.size() != pf.regularNotes) {
		notes.clear();
		return false;
	}
	if (!pf.spam.empty() && hasSameColumnInterior(notes, pf.spam)) {
		notes.clear();
		return false;
	}
	tracks = std::move(pf.spam);
	return true;
}

static bool decodeCurrentFull(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	const U128 total = pf.totalNotes;
	if (total.hi != 0 || total.lo > 0xFFFFFFFFull) return false;
	if (total.lo > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	std::vector<Note> regular;
	if (pf.regularNotes > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	regular.reserve((size_t)pf.regularNotes);
	for (size_t s = 0; s < pf.shards.size(); ++s) {
		if (!decodeShardNotes(data, pf, pf.shards[s], regular)) return false;
	}
	if ((uint64_t)regular.size() != pf.regularNotes) return false;
	if (!pf.spam.empty() && hasSameColumnInterior(regular, pf.spam)) return false;

	std::vector<Note> expanded;
	if (!pf.spam.empty()) {
		if (pf.spam.size() == 1u) {
			const SpamTrack& t = pf.spam[0];
			if (t.count > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
			expanded.reserve((size_t)t.count);
			for (uint64_t j = 0; j < t.count; ++j) {
				Note n;
				n.pos = spamTrackPos(t.basePos, t.step, j);
				n.dur = t.dur;
				n.idx = t.idx;
				n.kindLo = t.kindLo;
				expanded.push_back(n);
			}
		} else {
			std::vector<uint64_t> cur(pf.spam.size(), 0ull);
			for (;;) {
				size_t best = pf.spam.size();
				double bestPos = 0.0;
				for (size_t ti = 0; ti < pf.spam.size(); ++ti) {
					if (cur[ti] >= pf.spam[ti].count) continue;
					const double p = spamTrackPos(pf.spam[ti].basePos, pf.spam[ti].step, cur[ti]);
					if (best == pf.spam.size() || p < bestPos) { best = ti; bestPos = p; }
				}
				if (best == pf.spam.size()) break;
				const SpamTrack& t = pf.spam[best];
				if (expanded.size() >= total.lo) return false;
				Note n;
				n.pos = bestPos;
				n.dur = t.dur;
				n.idx = t.idx;
				n.kindLo = t.kindLo;
				expanded.push_back(n);
				++cur[best];
			}
		}
	}
	if ((uint64_t)regular.size() + (uint64_t)expanded.size() != total.lo) return false;
	out.reserve((size_t)total.lo);
	out.insert(out.end(), regular.begin(), regular.end());
	out.insert(out.end(), expanded.begin(), expanded.end());
	std::stable_sort(out.begin(), out.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
	return true;
}

static bool parseCurrentFile(const uint8_t* data, size_t size, uint32_t& shardCount, U128& totalNotes) {
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	if (pf.shards.size() > 0xFFFFFFFFull) return false;
	shardCount = (uint32_t)pf.shards.size();
	totalNotes = pf.totalNotes;
	return true;
}

static bool dirEntryCurrent(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out) {
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	if ((size_t)idx >= pf.shards.size()) return false;
	const ParsedShard& ps = pf.shards[(size_t)idx];
	out.sec = ps.st.sec;
	out.noteCount = U128(ps.st.noteCount);
	out.payloadOffset = ps.offset;
	out.payloadBytes = ps.bytes;
	out.firstPosMs = ps.firstPosMs;
	out.lastPosMs = ps.lastPosMs;
	out.lane = 0;
	out.type = 0;
	out.index = 0;
	return true;
}

// ---------------------------------------------------------------------------
// Legacy format (v11 and v12) compatibility wrappers.
// ---------------------------------------------------------------------------

enum class FileFormat { Invalid, Current, Legacy12, Legacy11 };

static FileFormat detectFormat(const uint8_t* data, size_t size) {
	if (!data) return FileFormat::Invalid;
	if (size >= 18 && std::memcmp(data, kMagic, 16) == 0) {
		if (readU16(data + kHeaderVersionOffset) == kVersion) return FileFormat::Current;
		return FileFormat::Invalid;
	}
	if (size >= 18 && std::memcmp(data, "FVC8-SOA-SHARD12", 16) == 0
			&& readU16(data + 16) == 12) {
		return FileFormat::Legacy12;
	}
	if (size >= 6 && std::memcmp(data, "FVC8", 4) == 0 && readU16(data + 4) == 11) {
		return FileFormat::Legacy11;
	}
	return FileFormat::Invalid;
}

static void convertNote12(const legacy12::Note& src, Note& dst) {
	dst.pos = src.pos;
	dst.dur = src.dur;
	dst.idx = src.idx;
	dst.kindLo = src.kindLo;
}
static void convertNote11(const legacy11::Note& src, Note& dst) {
	dst.pos = src.pos;
	dst.dur = src.dur;
	dst.idx = src.idx;
	dst.kindLo = src.kindLo;
}
static void convertTrack12(const legacy12::SpamTrack& src, SpamTrack& dst) {
	dst.basePos = src.basePos;
	dst.step = src.step;
	dst.dur = src.dur;
	dst.count = src.count;
	dst.idx = src.idx;
	dst.kindLo = src.kindLo;
}
static void convertTrack11(const legacy11::SpamTrack& src, SpamTrack& dst) {
	dst.basePos = src.basePos;
	dst.step = src.step;
	dst.dur = src.dur;
	dst.count = src.count;
	dst.idx = src.idx;
	dst.kindLo = src.kindLo;
}

static bool parseLegacy12File(const uint8_t* data, size_t size, uint32_t& shardCount,
		U128& totalNotes) {
	legacy12::U128 lt;
	if (!legacy12::parseFile(data, size, shardCount, lt)) return false;
	totalNotes = U128(lt.lo, lt.hi);
	return true;
}
static bool parseLegacy11File(const uint8_t* data, size_t size, uint32_t& shardCount,
		U128& totalNotes) {
	legacy11::U128 lt;
	if (!legacy11::parseFile(data, size, shardCount, lt)) return false;
	totalNotes = U128(lt.lo, lt.hi);
	return true;
}

static bool parseLegacy12Shard(const uint8_t* data, size_t size, ShardStats& st) {
	legacy12::ShardStats ls;
	if (!legacy12::parseShardHeader(data, size, ls)) return false;
	st.sec = ls.sec;
	st.noteCount = ls.noteCount;
	st.durationCount = ls.durationCount;
	st.hasDurations = ls.hasDurations;
	st.firstPosMs = ls.firstPosMs;
	st.lastPosMs = ls.lastPosMs;
	st.leafIdBytes = 1;
	return true;
}
static bool parseLegacy11Shard(const uint8_t* data, size_t size, ShardStats& st) {
	legacy11::ShardStats ls;
	if (!legacy11::parseShardHeader(data, size, ls)) return false;
	st = ShardStats();
	st.sec = (int64_t)std::floor(ls.firstPos);
	st.noteCount = ls.noteCount;
	st.durationCount = 0;
	st.hasDurations = false;
	st.firstPosMs = ls.firstPos * 1000.0;
	st.lastPosMs = ls.lastPos * 1000.0;
	st.leafIdBytes = 1;
	return true;
}

static bool dirEntryLegacy12(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out) {
	legacy12::DirEntry le;
	if (!legacy12::dirEntryAt(data, size, idx, le)) return false;
	out.sec = le.sec;
	out.noteCount = U128(le.noteCount.lo, le.noteCount.hi);
	out.payloadOffset = le.payloadOffset;
	out.payloadBytes = le.payloadBytes;
	out.firstPosMs = le.firstPosMs;
	out.lastPosMs = le.lastPosMs;
	out.lane = le.lane;
	out.type = le.type;
	out.index = le.index;
	return true;
}
static bool dirEntryLegacy11(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out) {
	legacy11::DirEntry le;
	if (!legacy11::dirEntryAt(data, size, idx, le)) return false;
	out.sec = le.sec;
	out.noteCount = U128(le.noteCount.lo, le.noteCount.hi);
	out.payloadOffset = le.payloadOffset;
	out.payloadBytes = le.payloadBytes;
	out.firstPosMs = le.firstPos * 1000.0;
	out.lastPosMs = le.lastPos * 1000.0;
	out.lane = 0;
	out.type = 0;
	out.index = 0;
	return true;
}

static bool decodeLegacy12Compact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks) {
	std::vector<legacy12::Note> ln;
	std::vector<legacy12::SpamTrack> lt;
	if (!legacy12::decodeFileCompact(data, size, ln, lt)) return false;
	notes.resize(ln.size());
	for (size_t i = 0; i < ln.size(); ++i) convertNote12(ln[i], notes[i]);
	tracks.resize(lt.size());
	for (size_t i = 0; i < lt.size(); ++i) convertTrack12(lt[i], tracks[i]);
	return true;
}
static bool decodeLegacy11Compact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks) {
	std::vector<legacy11::Note> ln;
	std::vector<legacy11::SpamTrack> lt;
	if (!legacy11::decodeFileCompact(data, size, ln, lt)) return false;
	notes.resize(ln.size());
	for (size_t i = 0; i < ln.size(); ++i) convertNote11(ln[i], notes[i]);
	tracks.resize(lt.size());
	for (size_t i = 0; i < lt.size(); ++i) convertTrack11(lt[i], tracks[i]);
	return true;
}
static bool decodeLegacy12Full(const uint8_t* data, size_t size, std::vector<Note>& out) {
	std::vector<legacy12::Note> ln;
	if (!legacy12::decodeFile(data, size, ln)) return false;
	out.resize(ln.size());
	for (size_t i = 0; i < ln.size(); ++i) convertNote12(ln[i], out[i]);
	return true;
}
static bool decodeLegacy11Full(const uint8_t* data, size_t size, std::vector<Note>& out) {
	std::vector<legacy11::Note> ln;
	if (!legacy11::decodeFile(data, size, ln)) return false;
	out.resize(ln.size());
	for (size_t i = 0; i < ln.size(); ++i) convertNote11(ln[i], out[i]);
	return true;
}

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st) {
	// This API receives a standalone shard payload, not a whole file, so it
	// cannot use the file magic. Try the current shard layout first, then the
	// legacy shard payload layouts for old-format compatibility.
	double first = 0.0, last = 0.0;
	if (parseShardPayload(data, (uint64_t)size, st, first, last)) return true;
	if (parseLegacy12Shard(data, size, st)) return true;
	if (parseLegacy11Shard(data, size, st)) return true;
	return false;
}

bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, U128& totalNotes) {
	const FileFormat fmt = detectFormat(data, size);
	if (fmt == FileFormat::Current) return parseCurrentFile(data, size, shardCount, totalNotes);
	if (fmt == FileFormat::Legacy12) return parseLegacy12File(data, size, shardCount, totalNotes);
	if (fmt == FileFormat::Legacy11) return parseLegacy11File(data, size, shardCount, totalNotes);
	return false;
}

bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out) {
	const FileFormat fmt = detectFormat(data, size);
	if (fmt == FileFormat::Current) return dirEntryCurrent(data, size, idx, out);
	if (fmt == FileFormat::Legacy12) return dirEntryLegacy12(data, size, idx, out);
	if (fmt == FileFormat::Legacy11) return dirEntryLegacy11(data, size, idx, out);
	return false;
}

bool parseFileSpamTracks(const uint8_t* data, size_t size, std::vector<SpamTrack>& out) {
	out.clear();
	const FileFormat fmt = detectFormat(data, size);
	if (fmt == FileFormat::Current) {
		ParsedFile pf;
		if (!parseFileInternal(data, size, pf)) return false;
		out = std::move(pf.spam);
		return true;
	}
	if (fmt == FileFormat::Legacy12) {
		std::vector<legacy12::SpamTrack> lt;
		if (!legacy12::parseFileSpamTracks(data, size, lt)) return false;
		out.resize(lt.size());
		for (size_t i = 0; i < lt.size(); ++i) convertTrack12(lt[i], out[i]);
		return true;
	}
	if (fmt == FileFormat::Legacy11) {
		std::vector<Note> ignored;
		std::vector<SpamTrack> tracks;
		if (!decodeLegacy11Compact(data, size, ignored, tracks)) return false;
		out = std::move(tracks);
		return true;
	}
	return false;
}

bool decodeFileCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks) {
	const FileFormat fmt = detectFormat(data, size);
	notes.clear();
	tracks.clear();
	if (fmt == FileFormat::Current) return decodeCurrentCompact(data, size, notes, tracks);
	if (fmt == FileFormat::Legacy12) return decodeLegacy12Compact(data, size, notes, tracks);
	if (fmt == FileFormat::Legacy11) return decodeLegacy11Compact(data, size, notes, tracks);
	return false;
}

bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	const FileFormat fmt = detectFormat(data, size);
	out.clear();
	if (fmt == FileFormat::Current) return decodeCurrentFull(data, size, out);
	if (fmt == FileFormat::Legacy12) return decodeLegacy12Full(data, size, out);
	if (fmt == FileFormat::Legacy11) return decodeLegacy11Full(data, size, out);
	return false;
}

}
