#include "include/chart_format.h"

#include <cstddef>

namespace fvc8 {

static thread_local std::vector<Note> g_workNotes;

void putU32(std::vector<uint8_t>& o, uint32_t v) {
	const size_t at = o.size();
	o.resize(at + 4);
	std::memcpy(o.data() + at, &v, 4);
}
void putU64(std::vector<uint8_t>& o, uint64_t v) {
	const size_t at = o.size();
	o.resize(at + 8);
	std::memcpy(o.data() + at, &v, 8);
}
void putF64(std::vector<uint8_t>& o, double d) { putU64(o, dblBits(d)); }
void writeU32At(std::vector<uint8_t>& o, size_t at, uint32_t v) {
	std::memcpy(o.data() + at, &v, 4);
}
static inline void writeU64At(std::vector<uint8_t>& o, size_t at, uint64_t v) {
	std::memcpy(o.data() + at, &v, 8);
}
static inline void writeF64At(std::vector<uint8_t>& o, size_t at, double d) {
	const uint64_t b = dblBits(d);
	std::memcpy(o.data() + at, &b, 8);
}

static void sortByPos(std::vector<Note>& notes) {
	for (size_t i = 1; i < notes.size(); ++i) {
		if (notes[i].pos < notes[i - 1].pos) {
			std::stable_sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
			return;
		}
	}
}

static inline bool normalizeNote(Note& n) {
	n.pos = normPos(n.pos);
	n.dur = normDur(n.dur);
	return n.idx != 0xFFFFFFFFu;
}

static inline double posMsOf(const Note& n) {
	return n.pos * 1000.0;
}

static inline bool posMsToSecond(double ms, uint64_t& sec) {
	if (!(ms >= 0.0) || !std::isfinite(ms)) return false;
	const double sd = std::floor(ms / 1000.0);
	if (!(sd >= 0.0) || !(sd <= (double)kMaxExactIndex)) return false;
	sec = (uint64_t)sd;
	return true;
}

struct LeafKey {
	uint32_t lane = 0;
	uint32_t type = 0;
	uint32_t idx = 0;
};
static inline bool leafKeyLess(const LeafKey& a, const LeafKey& b) {
	if (a.lane != b.lane) return a.lane < b.lane;
	if (a.type != b.type) return a.type < b.type;
	return a.idx < b.idx;
}
static inline bool noteKeyLess(const Note& a, const Note& b) {
	const uint32_t al = a.lane(), bl = b.lane();
	if (al != bl) return al < bl;
	const uint32_t at = a.type(), bt = b.type();
	if (at != bt) return at < bt;
	return a.idx < b.idx;
}
static inline LeafKey leafKeyOf(const Note& n) {
	LeafKey k;
	k.lane = n.lane();
	k.type = n.type();
	k.idx = n.idx;
	return k;
}
static uint32_t leafIdOf(const std::vector<LeafKey>& leaves, const Note& n) {
	const LeafKey key = leafKeyOf(n);
	size_t lo = 0, hi = leaves.size();
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (leafKeyLess(leaves[mid], key)) lo = mid + 1;
		else hi = mid;
	}
	return (uint32_t)lo;
}

struct TypeRange {
	uint32_t type = 0;
	size_t leafBegin = 0;
	size_t leafEnd = 0;
};
struct LaneRange {
	uint32_t lane = 0;
	size_t typeBegin = 0;
	size_t typeEnd = 0;
};

static bool writeGlobalShard(std::vector<uint8_t>& out, const std::vector<Note>& regular,
		size_t begin, size_t end, uint64_t sec, const std::vector<LeafKey>& leaves,
		uint32_t leafIdBytes) {
	const uint64_t n = (uint64_t)(end - begin);
	if (n == 0 || n > 0xFFFFFFFFull) return false;
	uint64_t durCount = 0;
	for (size_t i = begin; i < end; ++i)
		if (dblBits(regular[i].dur) != 0ull) ++durCount;
	const bool hasDur = durCount > 0;
	const uint64_t total = shardPayloadBytes(n, durCount, hasDur, leafIdBytes);
	if (total > (uint64_t)SIZE_MAX || total > (uint64_t)SIZE_MAX - (uint64_t)out.size()) return false;
	const size_t off = out.size();
	out.resize(off + (size_t)total);
	uint8_t* const p = out.data() + off;
	std::memcpy(p + 0, &sec, 8);
	std::memcpy(p + 8, &n, 8);
	const uint64_t hasBool = hasDur ? 1ull : 0ull;
	std::memcpy(p + 16, &hasBool, 8);
	const uint64_t leafBytesWord = (uint64_t)leafIdBytes;
	std::memcpy(p + 24, &leafBytesWord, 8);
	uint8_t* q = p + kShardHeaderBytes;
	for (size_t i = begin; i < end; ++i) {
		const uint32_t leafId = leafIdOf(leaves, regular[i]);
		if (leafIdBytes == 1u) {
			q[0] = (uint8_t)(leafId & 0xFFu);
		} else if (leafIdBytes == 2u) {
			q[0] = (uint8_t)(leafId & 0xFFu);
			q[1] = (uint8_t)((leafId >> 8) & 0xFFu);
		} else {
			q[0] = (uint8_t)(leafId & 0xFFu);
			q[1] = (uint8_t)((leafId >> 8) & 0xFFu);
			q[2] = (uint8_t)((leafId >> 16) & 0xFFu);
			q[3] = (uint8_t)((leafId >> 24) & 0xFFu);
		}
		q += leafIdBytes;
	}
	for (size_t i = begin; i < end; ++i) {
		const uint64_t b = dblBits(posMsOf(regular[i]));
		std::memcpy(q, &b, 8);
		q += 8;
	}
	if (hasDur) {
		for (size_t i = begin; i < end; ++i) {
			if (dblBits(regular[i].dur) == 0ull) continue;
			const uint64_t b = dblBits(regular[i].dur);
			std::memcpy(q, &b, 8);
			q += 8;
		}
		const uint64_t bitBytes = (n + 7u) / 8u;
		uint8_t* const bits = q;
		std::memset(bits, 0, (size_t)bitBytes);
		for (size_t i = begin; i < end; ++i) {
			if (dblBits(regular[i].dur) == 0ull) continue;
			const size_t local = i - begin;
			bits[local >> 3] |= (uint8_t)(1u << (local & 7u));
		}
		q += bitBytes;
	}
	return (size_t)(q - p) == (size_t)total;
}

struct DetectedRun {
	size_t begin = 0;
	size_t end = 0;
	SpamTrack track;
};

static inline bool sameTrackStyle(const Note& a, const Note& b) {
	return a.kindLo == b.kindLo && a.idx == b.idx && dblBits(a.dur) == dblBits(b.dur);
}

// Finds maximal runs of notes that form an exact spam track: same lane, type,
// index and duration; strictly increasing positions; step below the 0.05 ms
// skip gap; every position equals spamTrackPos(basePos, step, k) bit-for-bit.
static void detectSpamTracks(const std::vector<Note>& sorted, std::vector<DetectedRun>& out) {
	out.clear();
	const size_t n = sorted.size();
	size_t i = 0;
	while (i + 1 < n) {
		const Note& first = sorted[i];
		const Note& second = sorted[i + 1];
		const double step = second.pos - first.pos;
		if (!(step > 0.0) || !(step < kSpamAutoDetectMaxStep) || !sameTrackStyle(first, second)
				|| dblBits(second.pos) != dblBits(spamTrackPos(first.pos, step, 1))) {
			++i;
			continue;
		}
		size_t j = i + 2;
		while (j < n && (uint64_t)(j - i) < (uint64_t)kSpamTrackMaxNotes32
				&& sameTrackStyle(first, sorted[j])
				&& sorted[j].pos > sorted[j - 1].pos
				&& dblBits(sorted[j].pos) == dblBits(spamTrackPos(first.pos, step, (uint64_t)(j - i)))) {
			++j;
		}
		if (j - i >= (size_t)kSpamTrackMinNotes) {
			DetectedRun run;
			run.begin = i;
			run.end = j;
			run.track.basePos = first.pos;
			run.track.step = step;
			run.track.dur = first.dur;
			run.track.count = (uint64_t)(j - i);
			run.track.idx = first.idx;
			run.track.kindLo = first.kindLo;
			out.push_back(run);
			i = j;
			continue;
		}
		++i;
	}
}

struct ShardRange {
	uint64_t sec = 0;
	size_t begin = 0;
	size_t end = 0;
};

static bool encodeHierarchy(const std::vector<Note>& sortedRegular, std::vector<Note>& work,
		std::vector<uint8_t>& out, uint64_t& laneRootOffset, uint64_t& shardCount,
		uint64_t& shardTableOffset, U128& regularNotesOut) {
	laneRootOffset = 0;
	shardCount = 0;
	shardTableOffset = 0;
	regularNotesOut = U128((uint64_t)sortedRegular.size());
	if (sortedRegular.empty()) return true;
	if (sortedRegular.size() > (size_t)UINT64_MAX) return false;

	// Build the global lane -> type -> index dictionary. Leaf ids follow the
	// traversal order of the hierarchy (lane asc, type asc, index asc).
	work.assign(sortedRegular.begin(), sortedRegular.end());
	std::stable_sort(work.begin(), work.end(), [](const Note& a, const Note& b) {
		return noteKeyLess(a, b);
	});
	std::vector<LeafKey> leaves;
	leaves.reserve(work.size());
	for (const Note& n : work) {
		const LeafKey k = leafKeyOf(n);
		if (leaves.empty() || leafKeyLess(leaves.back(), k)) leaves.push_back(k);
	}
	if (leaves.size() > 0xFFFFFFFFull) return false;
	std::vector<TypeRange> types;
	for (size_t i = 0; i < leaves.size();) {
		size_t j = i + 1;
		while (j < leaves.size() && leaves[j].lane == leaves[i].lane && leaves[j].type == leaves[i].type)
			++j;
		TypeRange tr;
		tr.type = leaves[i].type;
		tr.leafBegin = i;
		tr.leafEnd = j;
		types.push_back(tr);
		i = j;
	}
	std::vector<LaneRange> lanes;
	for (size_t i = 0; i < types.size();) {
		size_t j = i + 1;
		while (j < types.size() && leaves[types[j].leafBegin].lane == leaves[types[i].leafBegin].lane)
			++j;
		LaneRange lr;
		lr.lane = leaves[types[i].leafBegin].lane;
		lr.typeBegin = i;
		lr.typeEnd = j;
		lanes.push_back(lr);
		i = j;
	}

	// Validate all positions and split the stable time-ordered note list into
	// one global shard per occupied second.
	std::vector<ShardRange> shards;
	{
		double prevMs = -1.0;
		bool havePrev = false;
		for (size_t i = 0; i < sortedRegular.size();) {
			uint64_t sec = 0;
			const double ms = posMsOf(sortedRegular[i]);
			if (!posMsToSecond(ms, sec)) return false;
			size_t j = i + 1;
			while (j < sortedRegular.size()) {
				uint64_t nextSec = 0;
				const double nextMs = posMsOf(sortedRegular[j]);
				if (!posMsToSecond(nextMs, nextSec)) return false;
				if (nextMs < prevMs) return false;
				if (nextSec != sec) break;
				++j;
			}
			ShardRange sr;
			sr.sec = sec;
			sr.begin = i;
			sr.end = j;
			shards.push_back(sr);
			if (shards.size() > 0xFFFFFFFFull) return false;
			prevMs = posMsOf(sortedRegular[j - 1]);
			havePrev = true;
			i = j;
		}
		(void)havePrev;
	}
	// Validate nondecreasing positions inside each shard explicitly.
	for (const ShardRange& sr : shards) {
		double prev = -1.0;
		for (size_t i = sr.begin; i < sr.end; ++i) {
			const double ms = posMsOf(sortedRegular[i]);
			if (prev >= 0.0 && ms < prev) return false;
			prev = ms;
		}
	}
	const uint32_t leafIdBytes = leafIdBytesForCount((uint64_t)leaves.size());

	auto appendRegion = [&out](uint64_t bytes, uint64_t& off) -> bool {
		if (bytes > (uint64_t)SIZE_MAX || bytes > (uint64_t)SIZE_MAX - (uint64_t)out.size()) return false;
		off = (uint64_t)out.size();
		out.resize(out.size() + (size_t)bytes, 0u);
		return true;
	};

	uint64_t laneTableOff = 0;
	if (!appendRegion((uint64_t)kTableHeaderBytes + (uint64_t)lanes.size() * kLaneEntryBytes, laneTableOff))
		return false;
	laneRootOffset = laneTableOff;
	writeU64At(out, (size_t)laneTableOff, (uint64_t)lanes.size());
	for (size_t li = 0; li < lanes.size(); ++li) {
		const LaneRange& lr = lanes[li];
		uint64_t typeTableOff = 0;
		const uint64_t typeCount = (uint64_t)(lr.typeEnd - lr.typeBegin);
		if (!appendRegion((uint64_t)kTableHeaderBytes + typeCount * kTypeEntryBytes, typeTableOff))
			return false;
		const size_t laneAt = (size_t)laneTableOff + kTableHeaderBytes + li * kLaneEntryBytes;
		writeU32At(out, laneAt, lr.lane);
		writeU32At(out, laneAt + 4, 0u);
		writeU64At(out, laneAt + 8, typeTableOff);
		writeU64At(out, (size_t)typeTableOff, typeCount);
		for (size_t ti = lr.typeBegin; ti < lr.typeEnd; ++ti) {
			const TypeRange& tr = types[ti];
			uint64_t indexTableOff = 0;
			const uint64_t indexCount = (uint64_t)(tr.leafEnd - tr.leafBegin);
			if (!appendRegion((uint64_t)kTableHeaderBytes + indexCount * kIndexEntryBytes, indexTableOff))
				return false;
			const size_t typeAt = (size_t)typeTableOff + kTableHeaderBytes + (ti - lr.typeBegin) * kTypeEntryBytes;
			writeU32At(out, typeAt, tr.type);
			writeU32At(out, typeAt + 4, 0u);
			writeU64At(out, typeAt + 8, indexTableOff);
			writeU64At(out, (size_t)indexTableOff, indexCount);
			for (size_t gi = tr.leafBegin; gi < tr.leafEnd; ++gi) {
				const LeafKey& lk = leaves[gi];
				const size_t indexAt = (size_t)indexTableOff + kTableHeaderBytes
					+ (gi - tr.leafBegin) * kIndexEntryBytes;
				writeU32At(out, indexAt, lk.idx);
				writeU32At(out, indexAt + 4, (uint32_t)gi);
				writeU64At(out, indexAt + 8, 0ull);
			}
		}
	}

	// One chart-wide shard table and one shard payload per occupied second.
	shardCount = (uint64_t)shards.size();
	if (!appendRegion(shardCount * (uint64_t)kShardEntryBytes, shardTableOffset)) return false;
	for (size_t si = 0; si < shards.size(); ++si) {
		const ShardRange& sr = shards[si];
		const uint64_t shardOff = (uint64_t)out.size();
		if (!writeGlobalShard(out, sortedRegular, sr.begin, sr.end, sr.sec, leaves, leafIdBytes))
			return false;
		const uint64_t shardBytes = (uint64_t)out.size() - shardOff;
		const size_t entryAt = (size_t)shardTableOffset + si * kShardEntryBytes;
		writeU64At(out, entryAt, shardOff);
		writeU64At(out, entryAt + 8, shardBytes);
	}
	return true;
}

static void fillHeader(std::vector<uint8_t>& out, uint64_t totalBytes, U128 totalNotes,
		uint64_t regularNotes, uint64_t shardCount, uint64_t laneRoot,
		uint64_t spamOffset, uint64_t spamCount, uint64_t shardTableOffset) {
	std::memcpy(out.data(), kMagic, 16);
	const uint16_t ver = kVersion;
	const uint16_t hb = (uint16_t)kHeaderBytes;
	std::memcpy(out.data() + kHeaderVersionOffset, &ver, 2);
	std::memcpy(out.data() + kHeaderHeaderBytesOffset, &hb, 2);
	const uint32_t flags = 0u;
	std::memcpy(out.data() + kHeaderFlagsOffset, &flags, 4);
	writeU64At(out, kHeaderTotalBytesOffset, totalBytes);
	writeU64At(out, kHeaderTotalNotesLoOffset, totalNotes.lo);
	writeU64At(out, kHeaderTotalNotesHiOffset, totalNotes.hi);
	writeU64At(out, kHeaderRegularNotesOffset, regularNotes);
	writeU64At(out, kHeaderShardCountOffset, shardCount);
	writeU64At(out, kHeaderLaneRootOffset, laneRoot);
	writeU64At(out, kHeaderSpamOffset, spamOffset);
	writeU64At(out, kHeaderSpamCountOffset, spamCount);
	writeU64At(out, kHeaderShardTableOffset, shardTableOffset);
}

bool encodeFileWithTracks(const std::vector<Note>& notes,
		const std::vector<SpamTrack>& tracks, std::vector<uint8_t>& out) {
	out.clear();
	std::vector<Note> regular;
	regular.reserve(notes.size());
	for (Note n : notes) {
		if (!normalizeNote(n)) return false;
		regular.push_back(n);
	}
	sortByPos(regular);
	std::vector<SpamTrack> tr = tracks;
	for (const SpamTrack& t : tr) {
		if (!spamTrackValid(t, true)) return false;
	}
	std::stable_sort(tr.begin(), tr.end(), [](const SpamTrack& a, const SpamTrack& b) {
		return a.basePos < b.basePos;
	});
	if (!tr.empty() && !spamTrackArrayOrderOk(tr.data(), tr.size(), true)) return false;

	// Compress exact spam runs still present in regular notes (for example after
	// an editor materialized a track). Runs that collide with an explicit track
	// stay literal.
	{
		std::vector<DetectedRun> detected;
		detectSpamTracks(regular, detected);
		std::vector<DetectedRun> keep;
		for (const DetectedRun& run : detected) {
			const double runLast = spamTrackLastPos(run.track);
			bool overlaps = false;
			for (const SpamTrack& t : tr) {
				if (run.track.basePos <= spamTrackLastPos(t) && runLast >= t.basePos) { overlaps = true; break; }
			}
			if (!overlaps) keep.push_back(run);
		}
		if (!keep.empty()) {
			std::vector<Note> newRegular;
			newRegular.reserve(regular.size());
			size_t cursor = 0;
			for (const DetectedRun& run : keep) {
				for (size_t i = cursor; i < run.begin; ++i) newRegular.push_back(regular[i]);
				SpamTrack t = run.track;
				tr.push_back(t);
				cursor = run.end;
			}
			for (size_t i = cursor; i < regular.size(); ++i) newRegular.push_back(regular[i]);
			regular.swap(newRegular);
			std::stable_sort(tr.begin(), tr.end(), [](const SpamTrack& a, const SpamTrack& b) {
				return a.basePos < b.basePos;
			});
			if (!spamTrackArrayOrderOk(tr.data(), tr.size(), true)) return false;
		}
	}

	// A regular note strictly inside a spam track span must be on another
	// column. Notes at the exact first or last track position are allowed on
	// any column.
	for (const Note& n : regular) {
		for (const SpamTrack& t : tr) {
			if (n.pos < t.basePos) break;
			if (spamTrackInteriorSameColumn(t, n.pos, n.idx, n.lane())) return false;
		}
	}

	out.assign((size_t)kHeaderBytes, 0u);
	uint64_t laneRoot = 0, shardCount = 0, shardTableOffset = 0;
	U128 regularCount;
	if (!encodeHierarchy(regular, g_workNotes, out, laneRoot, shardCount, shardTableOffset, regularCount)) {
		out.clear();
		return false;
	}
	uint64_t spamOff = 0;
	U128 spamNotes;
	if (!tr.empty()) {
		if (tr.size() > (size_t)UINT64_MAX) { out.clear(); return false; }
		const uint64_t spamBytes = (uint64_t)tr.size() * kSpamTrackStructBytes;
		if (spamBytes > (uint64_t)SIZE_MAX || spamBytes > (uint64_t)SIZE_MAX - (uint64_t)out.size()) {
			out.clear();
			return false;
		}
		spamOff = (uint64_t)out.size();
		out.resize(out.size() + (size_t)spamBytes, 0u);
		for (size_t i = 0; i < tr.size(); ++i) {
			const SpamTrack& t = tr[i];
			const size_t at = (size_t)spamOff + i * kSpamTrackStructBytes;
			writeU64At(out, at + 0, dblBits(t.basePos));
			writeU64At(out, at + 8, dblBits(t.step));
			writeU64At(out, at + 16, dblBits(t.dur));
			writeU64At(out, at + 24, t.count);
			writeU64At(out, at + 32, spamTrackKindWord(t));
			spamNotes += U128(t.count);
		}
	}
	const U128 totalNotes = regularCount + spamNotes;
	if ((uint64_t)out.size() > (uint64_t)UINT64_MAX) { out.clear(); return false; }
	fillHeader(out, (uint64_t)out.size(), totalNotes, (uint64_t)regular.size(),
		shardCount, laneRoot, spamOff, (uint64_t)tr.size(), shardTableOffset);
	return true;
}

bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out) {
	out.clear();
	std::vector<Note>& notes = g_workNotes;
	notes.assign(in.begin(), in.end());
	for (Note& n : notes)
		if (!normalizeNote(n)) return false;
	sortByPos(notes);
	std::vector<DetectedRun> runs;
	detectSpamTracks(notes, runs);
	std::vector<Note> regular;
	regular.reserve(notes.size());
	std::vector<SpamTrack> tracks;
	tracks.reserve(runs.size());
	size_t cursor = 0;
	for (const DetectedRun& run : runs) {
		for (size_t i = cursor; i < run.begin; ++i) regular.push_back(notes[i]);
		tracks.push_back(run.track);
		cursor = run.end;
	}
	for (size_t i = cursor; i < notes.size(); ++i) regular.push_back(notes[i]);
	return encodeFileWithTracks(regular, tracks, out);
}

}
