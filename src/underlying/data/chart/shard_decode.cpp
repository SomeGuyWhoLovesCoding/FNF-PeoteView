#include "formats/funkin-view-vibe/chart_format.h"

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

static inline bool markerSlotOk(const uint8_t* elems, uint32_t at, uint64_t markerBits) {
	const uint8_t* p = elems + (size_t)at * 8u;
	if (getU64(p) != markerBits) return false;
	for (uint32_t k = 1u; k < kMarkerSlotElems; ++k)
		if (getU64(p + (size_t)k * 8u) != 0ull) return false;
	return true;
}

static inline SpamTrack readSpamTrack(const uint8_t* p) {
	SpamTrack t;
	t.basePos = bitsDbl(getU64(p + 0));
	t.step = bitsDbl(getU64(p + 8));
	t.dur = bitsDbl(getU64(p + 16));
	t.count = getU64(p + 24);
	spamTrackSetKindWord(t, getU64(p + 32));
	return t;
}

static bool hasSameColumnInterior(const std::vector<Note>& notes, const std::vector<SpamTrack>& tracks) {
	for (const SpamTrack& t : tracks) {
		if (t.count < 2ull) continue;
		const double last = spamTrackLastPos(t);
		for (const Note& n : notes) {
			if (n.idx == t.idx && n.lane() == t.lane() && n.pos > t.basePos && n.pos < last)
				return true;
		}
	}
	return false;
}

static inline bool isSpamShardHeaderWords(const uint8_t* elems, uint32_t elemCount) {
	if (elemCount < kSpamShardBaseElems) return false;
	return getU64(elems + (size_t)kMarkerSlotElems * 8u) == kSpamTrackMarker;
}

static inline bool spamDecodeAligned(const SpamTrack& a, const SpamTrack& b) {
	return a.count == b.count && dblBits(a.basePos) == dblBits(b.basePos) && dblBits(a.step) == dblBits(b.step);
}
static inline bool spamDecodeSameColumn(const SpamTrack& a, const SpamTrack& b) {
	return a.lane() == b.lane() && a.idx == b.idx;
}
static bool readSpamShardTracks(const uint8_t* elems, const ShardStats& st,
		std::vector<SpamTrack>& out) {
	if (!st.spamShard || st.spamTrackCount == 0u) return false;
	out.clear();
	out.reserve(st.spamTrackCount);
	double prevLast = 0.0;
	uint64_t totalNotes = 0;
	for (uint32_t i = 0; i < st.spamTrackCount; ++i) {
		const size_t at = (size_t)kSpamShardBaseElems + (size_t)i * kSpamTrackStructElems;
		const SpamTrack t = readSpamTrack(elems + at * 8u);
		if (!spamTrackValid(t, false)) return false;
		if (i > 0) {
			const SpamTrack& prev = out.back();
			if (t.basePos < prev.basePos) return false;
			// Overlapping markers are allowed on different columns, aligned
			// or not. The same column still conflicts.
			for (size_t j = out.size(); j-- > 0;) {
				if (!(t.basePos <= spamTrackLastPos(out[j]))) continue;
				if (spamDecodeSameColumn(out[j], t)) return false;
			}
		}
		prevLast = spamTrackLastPos(t);
		totalNotes += t.count;
		if (totalNotes > (uint64_t)kSpamTrackMaxNotes32) return false;
		out.push_back(t);
	}
	return totalNotes == (uint64_t)st.noteCount;
}

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st) {
	st = ShardStats();
	if (!data || size < kShardHeaderBytes) return false;
	st.elemCount = getU32(data + 0);
	st.noteCount = getU32(data + 4);
	st.laneRange = getU32(data + 8);
	st.typeRange = getU32(data + 12);
	st.indexRange = getU32(data + 16);
	st.incrementCount = getU32(data + 20);
	st.firstPos = getF64(data + 24);
	st.lastPos = getF64(data + 32);
	if (st.laneRange < 1u || st.laneRange > kMaxLane + 1u) return false;
	if (st.typeRange < 1u || st.typeRange > kMaxType + 1u) return false;
	if (st.indexRange < 1u) return false;
	if ((uint64_t)st.elemCount * 8u != (uint64_t)(size - kShardHeaderBytes)) return false;
	if (st.elemCount < kFixedMarkerElems) return false;
	const uint8_t* elems = data + kShardHeaderBytes;
	if (!markerSlotOk(elems, 0u, kNotePosMarker)) return false;

	if (isSpamShardHeaderWords(elems, st.elemCount)) {
		// Spam track shard: the marker opens an array of SpamTrack structs.
		if (st.elemCount < kSpamShardBaseElems) return false;
		if (!markerSlotOk(elems, kMarkerSlotElems, kSpamTrackMarker)) return false;
		if (st.incrementCount != 0u) return false;
		const uint64_t trackCount = getU64(elems + (size_t)kFixedMarkerElems * 8u);
		if (trackCount == 0ull || trackCount > 0xFFFFFFFFull) return false;
		if (spamShardElemCount(trackCount) != (uint64_t)st.elemCount) return false;
		if (dblBits(st.firstPos) >= 0x7FF0000000000000ull) return false;
		if (dblBits(st.lastPos) >= 0x7FF0000000000000ull) return false;
		if (!(st.firstPos >= 0.0) || !(st.lastPos >= st.firstPos)) return false;
		if ((dblBits(st.firstPos) & kSignBit) != 0ull) return false;
		if ((dblBits(st.lastPos) & kSignBit) != 0ull) return false;
		st.spamShard = true;
		st.spamTrackCount = (uint32_t)trackCount;
		st.spamTrackNotes = st.noteCount;
		std::vector<SpamTrack> tracks;
		if (!readSpamShardTracks(elems, st, tracks)) return false;
		if (dblBits(tracks.front().basePos) != dblBits(st.firstPos)) return false;
		double maxLast = spamTrackLastPos(tracks[0]);
		for (const SpamTrack& t : tracks) {
			const double l = spamTrackLastPos(t);
			if (l > maxLast) maxLast = l;
		}
		if (dblBits(maxLast) != dblBits(st.lastPos)) return false;
		uint32_t laneRange = 1, typeRange = 1, indexRange = 1;
		for (const SpamTrack& t : tracks) {
			if (t.lane() + 1u > laneRange) laneRange = t.lane() + 1u;
			if (t.type() + 1u > typeRange) typeRange = t.type() + 1u;
			if (t.idx + 1u > indexRange) indexRange = t.idx + 1u;
		}
		if (laneRange != st.laneRange || typeRange != st.typeRange || indexRange != st.indexRange)
			return false;
		return true;
	}

	if ((uint64_t)st.noteCount + (uint64_t)kFixedMarkerElems > (uint64_t)st.elemCount) return false;
	if (dblBits(st.firstPos) >= 0x7FF0000000000000ull) return false;
	if (dblBits(st.lastPos) >= 0x7FF0000000000000ull) return false;
	if ((dblBits(st.firstPos) & kSignBit) != 0ull) return false;
	if ((dblBits(st.lastPos) & kSignBit) != 0ull) return false;

	uint64_t cursor = kMarkerSlotElems;
	uint64_t produced = 0, seenMarkers = 0;
	bool foundDur = false;
	while (cursor + (uint64_t)kMarkerSlotElems <= (uint64_t)st.elemCount) {
		const uint8_t* q = elems + (size_t)cursor * 8u;
		const uint64_t word = getU64(q);
		if (word == kLaneIncrementMarker || word == kTypeIncrementMarker || word == kIndexIncrementMarker) {
			if (getU64(q + 8) != 0ull) return false;
			++seenMarkers;
			cursor += kMarkerSlotElems;
			continue;
		}
		if (word == kNoteDurMarker) {
			if (getU64(q + 8) != 0ull) return false;
			foundDur = true;
			cursor += kMarkerSlotElems;
			break;
		}
		if (word >= 0x7FF0000000000000ull) return false;
		if (produced >= (uint64_t)st.noteCount) return false;
		++produced;
		++cursor;
	}
	if (!foundDur) return false;
	if (produced != (uint64_t)st.noteCount) return false;
	if (seenMarkers != (uint64_t)st.incrementCount) return false;
	if (cursor + (uint64_t)st.noteCount != (uint64_t)st.elemCount) return false;
	if ((uint64_t)st.elemCount != shardElemCount(st.incrementCount, st.noteCount)) return false;
	if (st.noteCount == 0) {
		if (st.elemCount != kFixedMarkerElems || st.incrementCount != 0u) return false;
		if (st.firstPos != 0.0 || st.lastPos != 0.0) return false;
	}
	const uint32_t durStart = partStartElem(st, kDurationPart);
	if (durStart < kMarkerSlotElems) return false;
	if ((uint64_t)durStart + (uint64_t)kMarkerSlotElems + (uint64_t)st.noteCount != (uint64_t)st.elemCount) return false;
	if (!markerSlotOk(elems, durStart, kNoteDurMarker)) return false;
	return true;
}

bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, U128& totalNotes) {
	if (!data || size < kHeaderBytes) return false;
	if (std::memcmp(data, kMagic, 4) != 0) return false;
	const uint16_t version = (uint16_t)(data[4] | ((uint16_t)data[5] << 8u));
	const uint16_t headerBytes = (uint16_t)(data[6] | ((uint16_t)data[7] << 8u));
	const uint32_t flags = getU32(data + 8);
	shardCount = getU32(data + 12);
	const uint32_t dirEntryBytes = getU32(data + 16);
	const uint32_t reserved = getU32(data + 20);
	totalNotes.lo = getU64(data + 24);
	totalNotes.hi = getU64(data + 32);
	const uint64_t dataOffset = getU64(data + 40);
	const uint64_t totalBytes = getU64(data + 48);
	if (version != kVersion || headerBytes != kHeaderBytes || flags != 0u) return false;
	if (dirEntryBytes != kDirEntryBytes || reserved != 0u) return false;
	if (dataOffset != (uint64_t)kHeaderBytes + (uint64_t)shardCount * kDirEntryBytes) return false;
	if (dataOffset > (uint64_t)size) return false;
	if (totalBytes != (uint64_t)size) return false;
	return true;
}

static inline void readDirEntryAt(const uint8_t* data, uint32_t idx, DirEntry& out) {
	const uint8_t* p = data + kHeaderBytes + (size_t)idx * kDirEntryBytes;
	out.sec = (int64_t)getU64(p + 0);
	out.noteCount = U128(getU64(p + 8), getU64(p + 16));
	out.payloadOffset = getU64(p + 24);
	out.payloadBytes = getU64(p + 32);
	out.firstPos = getF64(p + 40);
	out.lastPos = getF64(p + 48);
}

static inline bool dirEntryInBounds(const DirEntry& e, size_t size) {
	if (e.payloadOffset > (uint64_t)size) return false;
	if (e.payloadBytes > (uint64_t)size - e.payloadOffset) return false;
	if (e.payloadBytes < kShardHeaderBytes) return false;
	return true;
}

bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out) {
	uint32_t shardCount = 0;
	U128 totalNotes;
	if (!parseFile(data, size, shardCount, totalNotes)) return false;
	if (idx >= shardCount) return false;
	readDirEntryAt(data, idx, out);
	return dirEntryInBounds(out, size);
}

static bool decodeRegularShardBody(const uint8_t* data, const ShardStats& st, Note* dst) {
	const uint8_t* elems = data + kShardHeaderBytes;
	const uint32_t n = st.elemCount;
	const uint32_t durStart = partStartElem(st, kDurationPart);
	if (n < kFixedMarkerElems || durStart < kMarkerSlotElems || durStart >= n) return false;
	if ((uint64_t)durStart + (uint64_t)kMarkerSlotElems + (uint64_t)st.noteCount != (uint64_t)n) return false;
	const uint8_t* durData = elems + (size_t)(durStart + kMarkerSlotElems) * 8u;
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint32_t seenMarkers = 0;
	uint32_t k = 0;
	const uint8_t* p = elems + (size_t)kMarkerSlotElems * 8u;
	const uint8_t* end = elems + (size_t)durStart * 8u;
	bool havePos = false;
	double minPos = 0.0, maxPos = 0.0;
	auto emitNote = [&](double pos) -> bool {
		if (k >= st.noteCount) return false;
		const uint64_t dbits = getU64(durData + (size_t)k * 8u);
		if (dbits >= 0x7FF0000000000000ull) return false;
		const double dur = bitsDbl(dbits);
		if (!havePos) {
			havePos = true;
			minPos = maxPos = pos;
		} else {
			if (pos < minPos) minPos = pos;
			if (pos > maxPos) maxPos = pos;
		}
		Note& note = dst[k];
		note.pos = pos;
		note.dur = dur;
		note.idx = curIdx;
		note.kindLo = (curType << 8) | curLane;
		++k;
		return true;
	};
	while (p < end) {
		const uint64_t bits = getU64(p);
		if (bits == kLaneIncrementMarker || bits == kTypeIncrementMarker || bits == kIndexIncrementMarker) {
			if (p + (size_t)kMarkerSlotElems * 8u > end) return false;
			if (getU64(p + 8) != 0ull) return false;
			if (bits == kLaneIncrementMarker)
				curLane = (curLane + 1u >= st.laneRange) ? 0u : curLane + 1u;
			else if (bits == kTypeIncrementMarker)
				curType = (curType + 1u >= st.typeRange) ? 0u : curType + 1u;
			else
				curIdx = (curIdx + 1u >= st.indexRange) ? 0u : curIdx + 1u;
			++seenMarkers;
			p += (size_t)kMarkerSlotElems * 8u;
			continue;
		}
		if (bits >= 0x7FF0000000000000ull) return false;
		if (!emitNote(bitsDbl(bits))) return false;
		p += 8;
	}
	if (p != end) return false;
	if (k != st.noteCount) return false;
	if (seenMarkers != st.incrementCount) return false;
	if (havePos && (st.firstPos != minPos || st.lastPos != maxPos)) return false;
	return true;
}

bool decodeShardCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks, ShardStats* statsOut) {
	notes.clear();
	tracks.clear();
	ShardStats st;
	if (!parseShardHeader(data, size, st)) return false;
	const uint8_t* elems = data + kShardHeaderBytes;
	if (st.spamShard) {
		if (!readSpamShardTracks(elems, st, tracks)) {
			tracks.clear();
			return false;
		}
	} else {
		notes.resize(st.noteCount);
		if (!decodeRegularShardBody(data, st, notes.data())) {
			notes.clear();
			return false;
		}
	}
	if (statsOut) *statsOut = st;
	return true;
}

bool decodeShard(const uint8_t* data, size_t size, std::vector<Note>& out,
		ShardStats* statsOut) {
	out.clear();
	std::vector<Note> notes;
	std::vector<SpamTrack> tracks;
	ShardStats st;
	if (!decodeShardCompact(data, size, notes, tracks, &st)) return false;
	if (st.spamShard) {
		if ((uint64_t)st.noteCount > (uint64_t)SIZE_MAX / sizeof(Note)) return false;
		out.reserve(st.noteCount);
		for (const SpamTrack& t : tracks) {
			for (uint64_t j = 0; j < t.count; ++j) {
				Note n;
				n.pos = spamTrackPos(t.basePos, t.step, j);
				n.dur = t.dur;
				n.idx = t.idx;
				n.kindLo = t.kindLo;
				out.push_back(n);
			}
		}
		if (out.size() != (size_t)st.noteCount) {
			out.clear();
			return false;
		}
	} else {
		out.swap(notes);
	}
	if (statsOut) *statsOut = st;
	return true;
}

// Shared directory validation for compact and full file decode.
static bool decodePrepass(const uint8_t* data, size_t size, uint32_t& shardCount,
		U128& totalNotes, std::vector<DirEntry>& dir, std::vector<ShardStats>& stats) {
	dir.clear();
	stats.clear();
	if (!parseFile(data, size, shardCount, totalNotes)) return false;
	dir.resize(shardCount);
	stats.resize(shardCount);
	U128 dirNotes;
	uint64_t expectedOffset = (uint64_t)kHeaderBytes + (uint64_t)shardCount * kDirEntryBytes;
	uint64_t prevFirstBits = 0;
	bool havePrev = false;
	for (uint32_t s = 0; s < shardCount; ++s) {
		DirEntry& e = dir[s];
		readDirEntryAt(data, s, e);
		if (!dirEntryInBounds(e, size)) return false;
		if (e.payloadOffset != expectedOffset) return false;
		expectedOffset += e.payloadBytes;
		ShardStats& st = stats[s];
		if (!parseShardHeader(data + e.payloadOffset, (size_t)e.payloadBytes, st)) return false;
		if (e.noteCount != U128((uint64_t)st.noteCount)) return false;
		if (e.noteCount > totalNotes || dirNotes > totalNotes - e.noteCount) return false;
		dirNotes += e.noteCount;
		const uint64_t fb = dblBits(e.firstPos);
		const uint64_t lb = dblBits(e.lastPos);
		if (fb >= 0x7FF0000000000000ull || lb >= 0x7FF0000000000000ull) return false;
		if (e.noteCount.lo == 0ull && e.noteCount.hi == 0ull) {
			if (fb != 0ull || lb != 0ull || e.sec != 0) return false;
			if (st.noteCount != 0u || st.spamShard) return false;
		} else {
			if (fb != dblBits(st.firstPos) || lb != dblBits(st.lastPos)) return false;
			if (e.firstPos > e.lastPos) return false;
			if (secondOf(st.firstPos) != e.sec) return false;
			// Shards are ordered by start position. A regular shard may start
			// inside an earlier marker span when its notes sit on another
			// column, so the previous shard's end is not an ordering bound.
			if (havePrev && fb < prevFirstBits) return false;
			havePrev = true;
			prevFirstBits = fb;
		}
	}
	if (expectedOffset != (uint64_t)size) return false;
	if (dirNotes != totalNotes) return false;
	return true;
}

bool decodeFileCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks) {
	notes.clear();
	tracks.clear();
	uint32_t shardCount = 0;
	U128 totalNotes;
	std::vector<DirEntry> dir;
	std::vector<ShardStats> stats;
	if (!decodePrepass(data, size, shardCount, totalNotes, dir, stats)) return false;
	uint64_t regularTotal = 0;
	for (const ShardStats& st : stats) {
		if (!st.spamShard) regularTotal += st.noteCount;
	}
	if (regularTotal > (uint64_t)SIZE_MAX) return false;
	notes.reserve((size_t)regularTotal);
	for (uint32_t s = 0; s < shardCount; ++s) {
		const DirEntry& e = dir[s];
		const ShardStats& st = stats[s];
		const uint8_t* payload = data + e.payloadOffset;
		const uint8_t* elems = payload + kShardHeaderBytes;
		if (st.spamShard) {
			std::vector<SpamTrack> local;
			if (!readSpamShardTracks(elems, st, local)) {
				notes.clear();
				tracks.clear();
				return false;
			}
			tracks.insert(tracks.end(), local.begin(), local.end());
		} else {
			const size_t base = notes.size();
			notes.resize(base + st.noteCount);
			if (!decodeRegularShardBody(payload, st, notes.data() + base)) {
				notes.clear();
				tracks.clear();
				return false;
			}
		}
	}
	U128 got((uint64_t)notes.size());
	for (const SpamTrack& t : tracks) got += U128(t.count);
	if (got != totalNotes) {
		notes.clear();
		tracks.clear();
		return false;
	}
	if (hasSameColumnInterior(notes, tracks)) {
		notes.clear();
		tracks.clear();
		return false;
	}
	return true;
}

bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	uint32_t shardCount = 0;
	U128 totalNotes;
	std::vector<DirEntry> dir;
	std::vector<ShardStats> stats;
	if (!decodePrepass(data, size, shardCount, totalNotes, dir, stats)) return false;
	// A full in-memory note vector is bounded to 32-bit sizes.
	if (totalNotes.hi != 0 || totalNotes.lo > 0xFFFFFFFFull) return false;
	if (totalNotes.lo > (uint64_t)SIZE_MAX / sizeof(Note)) return false;
	out.reserve((size_t)totalNotes.lo);
	std::vector<SpamTrack> allTracks;
	std::vector<Note> regularForCheck;
	for (uint32_t s = 0; s < shardCount; ++s) {
		const DirEntry& e = dir[s];
		const ShardStats& st = stats[s];
		const uint8_t* payload = data + e.payloadOffset;
		if (st.spamShard) {
			const uint8_t* elems = payload + kShardHeaderBytes;
			std::vector<SpamTrack> tracks;
			if (!readSpamShardTracks(elems, st, tracks)) {
				out.clear();
				return false;
			}
			allTracks.insert(allTracks.end(), tracks.begin(), tracks.end());
			if (tracks.size() <= 1u) {
				for (const SpamTrack& t : tracks) {
					for (uint64_t j = 0; j < t.count; ++j) {
						Note n;
						n.pos = spamTrackPos(t.basePos, t.step, j);
						n.dur = t.dur;
						n.idx = t.idx;
						n.kindLo = t.kindLo;
						out.push_back(n);
					}
				}
			} else {
				// Full decode keeps notes time-ordered for chord tracks too.
				std::vector<uint64_t> cur(tracks.size(), 0ull);
				for (;;) {
					size_t best = tracks.size();
					double bestPos = 0.0;
					for (size_t ti = 0; ti < tracks.size(); ++ti) {
						if (cur[ti] >= tracks[ti].count) continue;
						const double p = spamTrackPos(tracks[ti].basePos, tracks[ti].step, cur[ti]);
						if (best == tracks.size() || p < bestPos) { best = ti; bestPos = p; }
					}
					if (best == tracks.size()) break;
					const SpamTrack& t = tracks[best];
					Note n;
					n.pos = bestPos;
					n.dur = t.dur;
					n.idx = t.idx;
					n.kindLo = t.kindLo;
					out.push_back(n);
					++cur[best];
				}
			}
		} else {
			const size_t base = out.size();
			out.resize(base + st.noteCount);
			if (!decodeRegularShardBody(payload, st, out.data() + base)) {
				out.clear();
				return false;
			}
			regularForCheck.insert(regularForCheck.end(), out.begin() + (long)base, out.end());
		}
	}
	if (U128((uint64_t)out.size()) != totalNotes) {
		out.clear();
		return false;
	}
	if (hasSameColumnInterior(regularForCheck, allTracks)) {
		out.clear();
		return false;
	}
	// A regular shard that starts inside an earlier marker span is stored
	// after the marker shard, so shard order alone is not time order.
	if (!std::is_sorted(out.begin(), out.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; }))
		std::stable_sort(out.begin(), out.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
	return true;
}

}
