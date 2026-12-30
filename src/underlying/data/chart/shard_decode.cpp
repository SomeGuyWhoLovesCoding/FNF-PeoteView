#include "formats/funkin-view-vibe/chart_format.h"

#include <limits>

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
	return bitsDbl(getU64(p));
}

bool parseFileHeader(const uint8_t* data, size_t size, FileHeaderInfo& out) {
	out = FileHeaderInfo();
	if (!data || size < (size_t)kHeaderBytes) return false;
	if (std::memcmp(data + kOffMagic, kMagic, kMagicBytes) != 0) return false;
	out.version = (uint16_t)((uint16_t)data[kOffVersion] | ((uint16_t)data[kOffVersion + 1] << 8));
	out.headerBytes = (uint16_t)((uint16_t)data[kOffHeaderBytes] | ((uint16_t)data[kOffHeaderBytes + 1] << 8));
	out.flags = getU32(data + kOffFlags);
	if (out.version != kVersion || out.headerBytes != (uint16_t)kHeaderBytes || out.flags != 0) return false;
	out.laneRange = getU64(data + kOffLaneRange);
	out.laneOffset = getU64(data + kOffLaneOffset);
	out.typeRange = getU64(data + kOffTypeRange);
	out.typeOffset = getU64(data + kOffTypeOffset);
	out.indexRange = getU64(data + kOffIndexRange);
	out.indexOffset = getU64(data + kOffIndexOffset);
	out.positionsOffset = getU64(data + kOffPositionsOffset);
	out.regularNoteCount = getU64(data + kOffRegularNoteCount);
	out.totalNotes = U128(getU64(data + kOffTotalNotesLo), getU64(data + kOffTotalNotesHi));
	out.spamOffset = getU64(data + kOffSpamOffset);
	out.spamBytes = getU64(data + kOffSpamBytes);
	out.spamTrackCount = getU64(data + kOffSpamTrackCount);
	out.totalBytes = getU64(data + kOffTotalBytes);
	out.dataOffset = getU64(data + kOffDataOffset);
	if (out.dataOffset != (uint64_t)kHeaderBytes) return false;
	if (out.positionsOffset != out.dataOffset) return false;
	if (out.totalBytes != (uint64_t)size) return false;
	if (out.laneRange < 1ull || out.laneRange > kMaxLaneRange) return false;
	if (out.typeRange < 1ull || out.typeRange > kMaxTypeRange) return false;
	if (out.indexRange < 1ull || out.indexRange > kMaxIndexRange) return false;
	if (out.positionsOffset > (uint64_t)size || out.laneOffset > (uint64_t)size
			|| out.typeOffset > (uint64_t)size || out.indexOffset > (uint64_t)size
			|| out.spamOffset > (uint64_t)size) return false;
	if (!(out.positionsOffset < out.laneOffset && out.laneOffset < out.typeOffset
			&& out.typeOffset < out.indexOffset && out.indexOffset < out.spamOffset)) return false;
	if (out.spamBytes < (uint64_t)kSpamHeaderBytes) return false;
	if (out.spamBytes > (uint64_t)size - out.spamOffset) return false;
	const uint64_t trackBytes = out.spamBytes - (uint64_t)kSpamHeaderBytes;
	if (trackBytes % (uint64_t)kSpamTrackBytes != 0) return false;
	if (trackBytes / (uint64_t)kSpamTrackBytes != out.spamTrackCount) return false;
	return true;
}

struct RawShardHeader {
	double startSec = 0.0;
	double spanSec = 0.0;
	uint64_t noteCount = 0;
	uint64_t halfCount[2] = { 0, 0 };
	uint64_t halfBytes[2] = { 0, 0 };
};

static bool readRawShardHeader(const uint8_t* payload, size_t payloadBytes, RawShardHeader& h) {
	if (!payload || payloadBytes < (size_t)kShardHeaderBytes) return false;
	h.startSec = getF64(payload + kShardOffStartSec);
	h.spanSec = getF64(payload + kShardOffSpanSec);
	h.noteCount = getU64(payload + kShardOffNoteCount);
	h.halfCount[0] = getU64(payload + kShardOffHalfCount0);
	h.halfCount[1] = getU64(payload + kShardOffHalfCount1);
	h.halfBytes[0] = getU64(payload + kShardOffHalfBytes0);
	h.halfBytes[1] = getU64(payload + kShardOffHalfBytes1);
	const uint64_t reserved = getU64(payload + kShardOffReserved);
	if (reserved != 0) return false;
	if (!(h.startSec >= 0.0) || !std::isfinite(h.startSec) || std::signbit(h.startSec)) return false;
	if (h.startSec > kMaxShardStartSec) return false;
	if (h.startSec != std::floor(h.startSec)) return false;
	if (dblBits(h.spanSec) != dblBits(kShardDurationSec)) return false;
	if (h.noteCount == 0) return false;
	if (h.halfCount[0] > h.noteCount) return false;
	if (h.halfCount[1] != h.noteCount - h.halfCount[0]) return false;
	const uint64_t bodyBytes = (uint64_t)payloadBytes - (uint64_t)kShardHeaderBytes;
	if (h.halfBytes[0] > bodyBytes) return false;
	if (h.halfBytes[1] > bodyBytes - h.halfBytes[0]) return false;
	if (h.halfBytes[0] + h.halfBytes[1] != bodyBytes) return false;
	return true;
}

template <typename Fn>
static bool parsePositionHalf(const uint8_t* p, uint64_t bytes, int64_t sec, uint32_t half,
		uint64_t expectedCount, double& prevPos, bool& havePrev,
		double& firstPos, bool& haveFirst, double& lastPos, uint64_t& holdCount, Fn&& onNote) {
	uint64_t cursor = 0;
	uint64_t count = 0;
	while (cursor < bytes) {
		if (bytes - cursor < 8ull) return false;
		const uint64_t word = getU64(p + cursor);
		cursor += 8;
		const bool hold = (word & kSignBit) != 0;
		const uint64_t posBits = word & ~kSignBit;
		if (posBits >= 0x7FF0000000000000ull) return false;
		const double pos = bitsDbl(posBits);
		if (!std::isfinite(pos) || !(pos >= 0.0) || std::signbit(pos)) return false;
		if (secondOf(pos) != sec || containerOfPos(pos) != half) return false;
		double dur = 0.0;
		if (hold) {
			if (bytes - cursor < 8ull) return false;
			const uint64_t durBits = getU64(p + cursor);
			cursor += 8;
			if ((durBits & kSignBit) != 0 || durBits >= 0x7FF0000000000000ull) return false;
			dur = bitsDbl(durBits);
			if (!(dur > 0.0) || !std::isfinite(dur)) return false;
			++holdCount;
		}
		if (havePrev && pos < prevPos) return false;
		prevPos = pos;
		havePrev = true;
		if (!haveFirst) {
			firstPos = pos;
			haveFirst = true;
		}
		lastPos = pos;
		if (count >= expectedCount) return false;
		onNote(count, pos, dur);
		++count;
	}
	return count == expectedCount;
}

static bool parsePositionShard(const uint8_t* payload, size_t payloadBytes, ShardStats& st) {
	RawShardHeader h;
	if (!readRawShardHeader(payload, payloadBytes, h)) return false;
	st = ShardStats();
	st.sec = (int64_t)h.startSec;
	st.startSec = h.startSec;
	st.spanSec = h.spanSec;
	st.noteCount = h.noteCount;
	st.halfNoteCount[0] = h.halfCount[0];
	st.halfNoteCount[1] = h.halfCount[1];
	st.halfBytes[0] = h.halfBytes[0];
	st.halfBytes[1] = h.halfBytes[1];
	uint64_t holdCount = 0;
	double prevPos = 0.0, firstPos = 0.0, lastPos = 0.0;
	bool havePrev = false, haveFirst = false;
	uint64_t off = kShardHeaderBytes;
	for (uint32_t half = 0; half < 2u; ++half) {
		if (!parsePositionHalf(payload + off, h.halfBytes[half], st.sec, half, h.halfCount[half],
				prevPos, havePrev, firstPos, haveFirst, lastPos, holdCount,
				[](uint64_t, double, double) {})) return false;
		off += h.halfBytes[half];
	}
	if (off != (uint64_t)payloadBytes) return false;
	if (!haveFirst) return false;
	st.holdCount = holdCount;
	st.firstPos = firstPos;
	st.lastPos = lastPos;
	return true;
}

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st) {
	if (!data) return false;
	return parsePositionShard(data, size, st);
}

struct ContainerMeta {
	uint64_t offset = 0;
	uint64_t bytes = 0;
	uint64_t shardCount = 0;
};

static bool readContainerMeta(const uint8_t* data, size_t size, uint64_t offset, ContainerMeta& out) {
	out = ContainerMeta();
	if (offset > (uint64_t)size) return false;
	if ((uint64_t)size - offset < (uint64_t)kContainerHeaderBytes) return false;
	const uint8_t* p = data + (size_t)offset;
	out.offset = offset;
	out.shardCount = getU64(p + kContainerOffShardCount);
	out.bytes = getU64(p + kContainerOffBytes);
	if (getU64(p + kContainerOffReserved0) != 0 || getU64(p + kContainerOffReserved1) != 0) return false;
	if (out.bytes < (uint64_t)kContainerHeaderBytes) return false;
	if (out.bytes > (uint64_t)size - offset) return false;
	if (out.shardCount > (std::numeric_limits<uint64_t>::max)() / (uint64_t)kShardDirEntryBytes) return false;
	if (out.shardCount > (std::numeric_limits<size_t>::max)() / (size_t)kShardDirEntryBytes) return false;
	const uint64_t dirBytes = out.shardCount * (uint64_t)kShardDirEntryBytes;
	if (dirBytes > out.bytes - (uint64_t)kContainerHeaderBytes) return false;
	return true;
}

struct RawDirEntry {
	int64_t sec = 0;
	uint64_t payloadOffset = 0;
	uint64_t payloadBytes = 0;
	uint64_t valueCount = 0;
};

static bool readContainerEntry(const uint8_t* data, size_t size, const ContainerMeta& c,
		uint64_t idx, uint64_t dirBase, RawDirEntry& out) {
	if (idx >= c.shardCount) return false;
	const uint64_t entryOff = c.offset + (uint64_t)kContainerHeaderBytes
		+ idx * (uint64_t)kShardDirEntryBytes;
	if (entryOff > (uint64_t)size || (uint64_t)size - entryOff < (uint64_t)kShardDirEntryBytes)
		return false;
	const uint8_t* p = data + (size_t)entryOff;
	out.sec = (int64_t)getU64(p + kShardDirOffSec);
	out.payloadOffset = getU64(p + kShardDirOffPayloadOffset);
	out.payloadBytes = getU64(p + kShardDirOffPayloadBytes);
	out.valueCount = getU64(p + kShardDirOffValueCount);
	if (out.sec < 0 || out.sec > 9000000000000000LL) return false;
	if (out.valueCount == 0) return false;
	if (out.payloadOffset < dirBase) return false;
	if (out.payloadOffset > c.offset + c.bytes) return false;
	if (out.payloadBytes < (uint64_t)kShardHeaderBytes) return false;
	if (out.payloadBytes > c.offset + c.bytes - out.payloadOffset) return false;
	return true;
}

struct ParsedMeta {
	FileHeaderInfo hdr;
	uint32_t shardCount = 0;
	std::vector<DirEntry> dir;
};

// Validates the complete file. Optionally decodes regular notes and spam
// tracks, and/or returns header and shard directory metadata.
static bool parseAll(const uint8_t* data, size_t size, ParsedMeta* meta, bool collect,
		std::vector<Note>* notesOut, std::vector<SpamTrack>* tracksOut) {
	if (!data) return false;
	FileHeaderInfo hdr;
	if (!parseFileHeader(data, size, hdr)) return false;
	if (hdr.spamOffset + hdr.spamBytes != (uint64_t)size) return false;

	ContainerMeta posMeta, laneMeta, typeMeta, indexMeta;
	if (!readContainerMeta(data, size, hdr.positionsOffset, posMeta)) return false;
	if (!readContainerMeta(data, size, hdr.laneOffset, laneMeta)) return false;
	if (!readContainerMeta(data, size, hdr.typeOffset, typeMeta)) return false;
	if (!readContainerMeta(data, size, hdr.indexOffset, indexMeta)) return false;
	if (posMeta.offset != hdr.positionsOffset) return false;
	if (laneMeta.offset != posMeta.offset + posMeta.bytes) return false;
	if (typeMeta.offset != laneMeta.offset + laneMeta.bytes) return false;
	if (indexMeta.offset != typeMeta.offset + typeMeta.bytes) return false;
	if (hdr.spamOffset != indexMeta.offset + indexMeta.bytes) return false;
	if (posMeta.shardCount != laneMeta.shardCount
			|| posMeta.shardCount != typeMeta.shardCount
			|| posMeta.shardCount != indexMeta.shardCount) return false;
	if (posMeta.shardCount > 0xFFFFFFFFull) return false;
	if (collect && hdr.regularNoteCount > (uint64_t)((std::numeric_limits<size_t>::max)() / sizeof(Note)))
		return false;
	if (meta) {
		meta->hdr = hdr;
		meta->shardCount = (uint32_t)posMeta.shardCount;
		meta->dir.clear();
		if (posMeta.shardCount > (uint64_t)((std::numeric_limits<size_t>::max)() / sizeof(DirEntry)))
			return false;
		meta->dir.reserve((size_t)posMeta.shardCount);
	}
	if (collect && notesOut) {
		notesOut->clear();
		if (hdr.regularNoteCount > 0) notesOut->reserve((size_t)hdr.regularNoteCount);
	}

	const ContainerMeta metas[4] = { posMeta, laneMeta, typeMeta, indexMeta };
	uint64_t expectedOffset[4];
	for (int p = 0; p < 4; ++p) {
		const uint64_t dirBytes = metas[p].shardCount * (uint64_t)kShardDirEntryBytes;
		expectedOffset[p] = metas[p].offset + (uint64_t)kContainerHeaderBytes + dirBytes;
	}
	uint64_t regularTotalLo = 0;
	uint64_t regularTotalHi = 0;
	uint64_t maxLane = 0, maxType = 0, maxIndex = 0;
	int64_t prevSec = -1;
	for (uint64_t si = 0; si < posMeta.shardCount; ++si) {
		RawDirEntry entries[4];
		const uint64_t dirBase[4] = {
			posMeta.offset + (uint64_t)kContainerHeaderBytes + (uint64_t)kShardDirEntryBytes * posMeta.shardCount,
			laneMeta.offset + (uint64_t)kContainerHeaderBytes + (uint64_t)kShardDirEntryBytes * laneMeta.shardCount,
			typeMeta.offset + (uint64_t)kContainerHeaderBytes + (uint64_t)kShardDirEntryBytes * typeMeta.shardCount,
			indexMeta.offset + (uint64_t)kContainerHeaderBytes + (uint64_t)kShardDirEntryBytes * indexMeta.shardCount
		};
		(void)dirBase;
		for (int p = 0; p < 4; ++p) {
			const uint64_t db = metas[p].offset + (uint64_t)kContainerHeaderBytes
				+ metas[p].shardCount * (uint64_t)kShardDirEntryBytes;
			if (!readContainerEntry(data, size, metas[p], si, db, entries[p])) return false;
			if (entries[p].payloadOffset != expectedOffset[p]) return false;
			expectedOffset[p] += entries[p].payloadBytes;
		}
		if (si > 0 && entries[0].sec <= prevSec) return false;
		prevSec = entries[0].sec;
		for (int p = 1; p < 4; ++p) {
			if (entries[p].sec != entries[0].sec || entries[p].valueCount != entries[0].valueCount)
				return false;
		}
		RawShardHeader sh[4];
		for (int p = 0; p < 4; ++p) {
			if (entries[p].payloadBytes > (uint64_t)(std::numeric_limits<size_t>::max)()) return false;
			const uint8_t* payload = data + (size_t)entries[p].payloadOffset;
			if (!readRawShardHeader(payload, (size_t)entries[p].payloadBytes, sh[p])) return false;
			if (sh[p].noteCount != entries[p].valueCount) return false;
		}
		if (dblBits(sh[0].startSec) != dblBits(sh[1].startSec)
				|| dblBits(sh[0].startSec) != dblBits(sh[2].startSec)
				|| dblBits(sh[0].startSec) != dblBits(sh[3].startSec)) return false;
		if (dblBits(sh[0].spanSec) != dblBits(sh[1].spanSec)
				|| dblBits(sh[0].spanSec) != dblBits(sh[2].spanSec)
				|| dblBits(sh[0].spanSec) != dblBits(sh[3].spanSec)) return false;
		if ((int64_t)sh[0].startSec != entries[0].sec) return false;
		for (uint32_t half = 0; half < 2u; ++half) {
			if (sh[1].halfCount[half] != sh[0].halfCount[half]
					|| sh[2].halfCount[half] != sh[0].halfCount[half]
					|| sh[3].halfCount[half] != sh[0].halfCount[half]) return false;
			if (sh[1].halfBytes[half] != sh[1].halfCount[half]) return false;
			if (sh[2].halfBytes[half] % 4ull != 0 || sh[2].halfBytes[half] / 4ull != sh[2].halfCount[half])
				return false;
			if (sh[3].halfBytes[half] % 4ull != 0 || sh[3].halfBytes[half] / 4ull != sh[3].halfCount[half])
				return false;
		}

		const uint8_t* posPayload = data + (size_t)entries[0].payloadOffset;
		const uint8_t* lanePayload = data + (size_t)entries[1].payloadOffset;
		const uint8_t* typePayload = data + (size_t)entries[2].payloadOffset;
		const uint8_t* indexPayload = data + (size_t)entries[3].payloadOffset;
		const uint8_t* laneBody = lanePayload + kShardHeaderBytes;
		const uint8_t* typeBody = typePayload + kShardHeaderBytes;
		const uint8_t* indexBody = indexPayload + kShardHeaderBytes;
		uint64_t holdCount = 0;
		double prevPos = 0.0, firstPos = 0.0, lastPos = 0.0;
		bool havePrev = false, haveFirst = false;
		bool valuesOk = true;
		uint64_t posOff = kShardHeaderBytes;
		uint64_t laneOff = 0, typeOff = 0, indexOff = 0;
		for (uint32_t half = 0; half < 2u; ++half) {
			const uint8_t* posHalf = posPayload + posOff;
			const uint8_t* laneHalf = laneBody + laneOff;
			const uint8_t* typeHalf = typeBody + typeOff;
			const uint8_t* indexHalf = indexBody + indexOff;
			const bool ok = parsePositionHalf(posHalf, sh[0].halfBytes[half], entries[0].sec, half,
					sh[0].halfCount[half], prevPos, havePrev, firstPos, haveFirst, lastPos, holdCount,
					[&](uint64_t k, double pos, double dur) {
						if (!valuesOk) return;
						const uint8_t lane = laneHalf[k];
						const uint32_t type = getU32(typeHalf + k * 4u);
						const uint32_t idx = getU32(indexHalf + k * 4u);
						if ((uint64_t)lane >= hdr.laneRange || (uint64_t)type >= hdr.typeRange
								|| (uint64_t)idx >= hdr.indexRange) {
							valuesOk = false;
							return;
						}
						if ((uint64_t)lane > maxLane) maxLane = lane;
						if ((uint64_t)type > maxType) maxType = type;
						if ((uint64_t)idx > maxIndex) maxIndex = idx;
						if (collect && notesOut) {
							Note n;
							n.pos = pos;
							n.dur = dur;
							n.idx = idx;
							n.kindLo = (type << 8) | (uint32_t)lane;
							notesOut->push_back(n);
						}
					});
			if (!ok || !valuesOk) return false;
			posOff += sh[0].halfBytes[half];
			laneOff += sh[1].halfBytes[half];
			typeOff += sh[2].halfBytes[half];
			indexOff += sh[3].halfBytes[half];
		}
		if (laneOff != (uint64_t)entries[1].payloadBytes - kShardHeaderBytes
				|| typeOff != (uint64_t)entries[2].payloadBytes - kShardHeaderBytes
				|| indexOff != (uint64_t)entries[3].payloadBytes - kShardHeaderBytes) return false;
		if (posOff != (uint64_t)entries[0].payloadBytes) return false;
		const uint64_t cnt = sh[0].noteCount;
		const uint64_t lo = regularTotalLo + cnt;
		regularTotalHi += (lo < regularTotalLo ? 1ull : 0ull);
		regularTotalLo = lo;
		if (meta) {
			DirEntry de;
			de.sec = entries[0].sec;
			de.noteCount = U128(cnt);
			de.payloadOffset = entries[0].payloadOffset;
			de.payloadBytes = entries[0].payloadBytes;
			de.firstPos = firstPos;
			de.lastPos = lastPos;
			meta->dir.push_back(de);
		}
	}
	for (int p = 0; p < 4; ++p) {
		if (expectedOffset[p] != metas[p].offset + metas[p].bytes) return false;
	}
	const U128 regularTotal(regularTotalLo, regularTotalHi);
	if (regularTotal != U128(hdr.regularNoteCount)) return false;
	if (regularTotalLo == 0 && regularTotalHi == 0) {
		if (hdr.laneRange != 1ull || hdr.typeRange != 1ull || hdr.indexRange != 1ull) return false;
	} else {
		if ((uint64_t)maxLane + 1ull != hdr.laneRange) return false;
		if ((uint64_t)maxType + 1ull != hdr.typeRange) return false;
		if ((uint64_t)maxIndex + 1ull != hdr.indexRange) return false;
	}

	// Spam-track section.
	if (hdr.spamTrackCount > (uint64_t)((std::numeric_limits<size_t>::max)() / sizeof(SpamTrack)))
		return false;
	const uint8_t* spam = data + (size_t)hdr.spamOffset;
	if (getU64(spam) != hdr.spamTrackCount) return false;
	if (getU64(spam + 8) != 0) return false;
	std::vector<SpamTrack> localTracks;
	localTracks.reserve((size_t)hdr.spamTrackCount);
	U128 trackNotes;
	for (uint64_t i = 0; i < hdr.spamTrackCount; ++i) {
		const uint8_t* rec = spam + kSpamHeaderBytes + (size_t)i * (size_t)kSpamTrackBytes;
		SpamTrack t;
		t.basePos = getF64(rec + 0);
		t.step = getF64(rec + 8);
		t.dur = getF64(rec + 16);
		t.count = getU64(rec + 24);
		spamTrackSetKindWord(t, getU64(rec + 32));
		if (!spamTrackValid(t, false)) return false;
		trackNotes += U128(t.count);
		localTracks.push_back(t);
	}
	if (!spamTrackArrayOrderOk(localTracks.data(), localTracks.size(), false)) return false;
	const U128 expectedTotal = U128(hdr.regularNoteCount) + trackNotes;
	if (expectedTotal != hdr.totalNotes) return false;
	if (tracksOut) *tracksOut = std::move(localTracks);
	return true;
}

bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, U128& totalNotes) {
	ParsedMeta meta;
	if (!parseAll(data, size, &meta, false, nullptr, nullptr)) return false;
	shardCount = meta.shardCount;
	totalNotes = meta.hdr.totalNotes;
	return true;
}

bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out) {
	ParsedMeta meta;
	if (!parseAll(data, size, &meta, false, nullptr, nullptr)) return false;
	if (idx >= meta.dir.size()) return false;
	out = meta.dir[idx];
	return true;
}

bool decodeFileCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks) {
	notes.clear();
	tracks.clear();
	if (!parseAll(data, size, nullptr, true, &notes, &tracks)) {
		notes.clear();
		tracks.clear();
		return false;
	}
	return true;
}

bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	std::vector<Note> regular;
	std::vector<SpamTrack> tracks;
	if (!decodeFileCompact(data, size, regular, tracks)) return false;
	U128 total((uint64_t)regular.size());
	for (const SpamTrack& t : tracks) total += U128(t.count);
	if (total.hi != 0 || total.lo > 0xFFFFFFFFull) return false;
	if (total.lo > (uint64_t)((std::numeric_limits<size_t>::max)() / sizeof(Note))) return false;

	struct ExpandedGroup {
		double base = 0.0;
		std::vector<Note> notes;
	};
	std::vector<ExpandedGroup> groups;
	size_t ti = 0;
	while (ti < tracks.size()) {
		size_t tj = ti + 1;
		double groupMaxLast = spamTrackLastPos(tracks[ti]);
		const double base = tracks[ti].basePos;
		while (tj < tracks.size() && tracks[tj].basePos <= groupMaxLast) {
			const double last = spamTrackLastPos(tracks[tj]);
			if (last > groupMaxLast) groupMaxLast = last;
			++tj;
		}
		uint64_t groupCount = 0;
		for (size_t k = ti; k < tj; ++k) {
			if (groupCount > (std::numeric_limits<uint64_t>::max)() - tracks[k].count) return false;
			groupCount += tracks[k].count;
		}
		if (groupCount > (uint64_t)((std::numeric_limits<size_t>::max)() / sizeof(Note))) return false;
		ExpandedGroup g;
		g.base = base;
		g.notes.reserve((size_t)groupCount);
		if (tj - ti == 1) {
			const SpamTrack& t = tracks[ti];
			for (uint64_t j = 0; j < t.count; ++j) {
				Note n;
				n.pos = spamTrackPos(t.basePos, t.step, j);
				n.dur = t.dur;
				n.idx = t.idx;
				n.kindLo = t.kindLo;
				g.notes.push_back(n);
			}
		} else {
			std::vector<uint64_t> cur(tj - ti, 0);
			for (;;) {
				size_t best = tj - ti;
				double bestPos = 0.0;
				for (size_t k = 0; k < tj - ti; ++k) {
					const SpamTrack& t = tracks[ti + k];
					if (cur[k] >= t.count) continue;
					const double p = spamTrackPos(t.basePos, t.step, cur[k]);
					if (best == tj - ti || p < bestPos) {
						best = k;
						bestPos = p;
					}
				}
				if (best == tj - ti) break;
				const SpamTrack& t = tracks[ti + best];
				Note n;
				n.pos = bestPos;
				n.dur = t.dur;
				n.idx = t.idx;
				n.kindLo = t.kindLo;
				g.notes.push_back(n);
				++cur[best];
			}
		}
		groups.push_back(std::move(g));
		ti = tj;
	}

	out.reserve((size_t)total.lo);
	size_t ri = 0, gi = 0, inn = 0;
	while (ri < regular.size() || gi < groups.size()) {
		if (gi >= groups.size()) {
			while (ri < regular.size()) out.push_back(regular[ri++]);
			break;
		}
		if (inn >= groups[gi].notes.size()) {
			++gi;
			inn = 0;
			continue;
		}
		const double sp = groups[gi].notes[inn].pos;
		if (ri >= regular.size()) {
			out.push_back(groups[gi].notes[inn++]);
			continue;
		}
		const double rp = regular[ri].pos;
		if (rp < sp) {
			out.push_back(regular[ri++]);
			continue;
		}
		if (sp < rp) {
			out.push_back(groups[gi].notes[inn++]);
			continue;
		}
		const bool regularFirst = dblBits(rp) == dblBits(groups[gi].base);
		if (regularFirst) {
			while (ri < regular.size() && regular[ri].pos == rp) out.push_back(regular[ri++]);
			while (gi < groups.size() && inn < groups[gi].notes.size()
					&& groups[gi].notes[inn].pos == rp) {
				out.push_back(groups[gi].notes[inn++]);
			}
		} else {
			while (gi < groups.size() && inn < groups[gi].notes.size()
					&& groups[gi].notes[inn].pos == rp) {
				out.push_back(groups[gi].notes[inn++]);
			}
			while (ri < regular.size() && regular[ri].pos == rp) out.push_back(regular[ri++]);
		}
	}
	if (out.size() != (size_t)total.lo) {
		out.clear();
		return false;
	}
	return true;
}

}
