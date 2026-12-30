#include "formats/funkin-view-vibe/chart_format.h"

#include <limits>

namespace fvc8 {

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
void writeU64At(std::vector<uint8_t>& o, size_t at, uint64_t v) {
	std::memcpy(o.data() + at, &v, 8);
}

static inline bool normalizeNote(Note& n) {
	n.pos = normPos(n.pos);
	n.dur = normDur(n.dur);
	return n.idx != 0xFFFFFFFFu;
}

static void sortByPos(std::vector<Note>& notes) {
	for (size_t i = 1; i < notes.size(); ++i) {
		if (notes[i].pos < notes[i - 1].pos) {
			std::stable_sort(notes.begin(), notes.end(),
					[](const Note& a, const Note& b) { return a.pos < b.pos; });
			return;
		}
	}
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
// index and duration; strictly increasing positions; step below the skip gap;
// every position equals spamTrackPos(basePos, step, k) bit-for-bit.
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
			// Only emit a track the decoder can validate. Very large base
			// positions with tiny steps fall back to literal regular notes.
			if (spamTrackValid(run.track, true)) {
				out.push_back(run);
				i = j;
				continue;
			}
		}
		++i;
	}
}

struct ShardSpan {
	int64_t sec = 0;
	size_t begin = 0;
	size_t split = 0;
	size_t end = 0;
	uint64_t halfCount[2] = { 0, 0 };
};

struct ContainerOffsets {
	uint64_t positionsOffset = 0;
	uint64_t positionsBytes = 0;
	uint64_t laneOffset = 0;
	uint64_t laneBytes = 0;
	uint64_t typeOffset = 0;
	uint64_t typeBytes = 0;
	uint64_t indexOffset = 0;
	uint64_t indexBytes = 0;
};

enum Plane {
	kPositionPlane = 0,
	kLanePlane = 1,
	kTypePlane = 2,
	kIndexPlane = 3
};

static bool buildShardSpans(const std::vector<Note>& notes, std::vector<ShardSpan>& spans) {
	spans.clear();
	size_t i = 0;
	while (i < notes.size()) {
		const int64_t sec = secondOf(notes[i].pos);
		size_t j = i + 1;
		while (j < notes.size() && secondOf(notes[j].pos) == sec) ++j;
		size_t split = j;
		for (size_t k = i; k < j; ++k) {
			if (containerOfPos(notes[k].pos) == 1u) {
				split = k;
				break;
			}
		}
		for (size_t k = split; k < j; ++k) {
			if (containerOfPos(notes[k].pos) != 1u) return false;
		}
		ShardSpan sp;
		sp.sec = sec;
		sp.begin = i;
		sp.split = split;
		sp.end = j;
		sp.halfCount[0] = (uint64_t)(split - i);
		sp.halfCount[1] = (uint64_t)(j - split);
		spans.push_back(sp);
		i = j;
	}
	return true;
}

// Appends one SoA plane container: container header, shard directory, then
// each 1-second mini shard payload (64-byte header plus two 500 ms halves).
static bool writeContainer(std::vector<uint8_t>& out, Plane plane,
		const std::vector<Note>& notes, const std::vector<ShardSpan>& spans,
		uint64_t& containerBytes) {
	const size_t maxSize = (std::numeric_limits<size_t>::max)();
	if (spans.size() > (maxSize - kContainerHeaderBytes) / kShardDirEntryBytes) return false;
	const size_t dirBytes = spans.size() * (size_t)kShardDirEntryBytes;
	const size_t start = out.size();
	if (start > maxSize - kContainerHeaderBytes - dirBytes) return false;
	out.resize(start + kContainerHeaderBytes + dirBytes, 0u);

	for (size_t si = 0; si < spans.size(); ++si) {
		const ShardSpan& sp = spans[si];
		if (out.size() > maxSize - kShardHeaderBytes) return false;
		const uint64_t payloadOffset = (uint64_t)out.size();
		out.resize(out.size() + kShardHeaderBytes, 0u);
		uint64_t halfBytes[2] = { 0, 0 };
		for (uint32_t h = 0; h < 2u; ++h) {
			const size_t begin = (h == 0u) ? sp.begin : sp.split;
			const size_t end = (h == 0u) ? sp.split : sp.end;
			const size_t dataStart = out.size();
			for (size_t i = begin; i < end; ++i) {
				const Note& n = notes[i];
				if (plane == kPositionPlane) {
					const bool hold = n.dur > 0.0;
					const uint64_t posBits = dblBits(n.pos) | (hold ? kSignBit : 0ull);
					if (out.size() > maxSize - 8u) return false;
					putU64(out, posBits);
					if (hold) {
						if (out.size() > maxSize - 8u) return false;
						putU64(out, dblBits(n.dur));
					}
				} else if (plane == kLanePlane) {
					if (out.size() >= maxSize) return false;
					out.push_back((uint8_t)(n.kindLo & 0xFFu));
				} else if (plane == kTypePlane) {
					if (out.size() > maxSize - 4u) return false;
					putU32(out, (uint32_t)(n.kindLo >> 8));
				} else {
					if (out.size() > maxSize - 4u) return false;
					putU32(out, n.idx);
				}
			}
			halfBytes[h] = (uint64_t)(out.size() - dataStart);
		}
		const uint64_t payloadBytes = (uint64_t)out.size() - payloadOffset;
		const uint64_t noteCount = (uint64_t)(sp.end - sp.begin);

		uint8_t* hdr = out.data() + payloadOffset;
		const double startSec = (double)sp.sec;
		const double spanSec = kShardDurationSec;
		const uint64_t zero = 0;
		std::memcpy(hdr + kShardOffStartSec, &startSec, 8);
		std::memcpy(hdr + kShardOffSpanSec, &spanSec, 8);
		std::memcpy(hdr + kShardOffNoteCount, &noteCount, 8);
		std::memcpy(hdr + kShardOffHalfCount0, &sp.halfCount[0], 8);
		std::memcpy(hdr + kShardOffHalfCount1, &sp.halfCount[1], 8);
		std::memcpy(hdr + kShardOffHalfBytes0, &halfBytes[0], 8);
		std::memcpy(hdr + kShardOffHalfBytes1, &halfBytes[1], 8);
		std::memcpy(hdr + kShardOffReserved, &zero, 8);

		uint8_t* de = out.data() + start + kContainerHeaderBytes + si * kShardDirEntryBytes;
		std::memcpy(de + kShardDirOffSec, &sp.sec, 8);
		std::memcpy(de + kShardDirOffPayloadOffset, &payloadOffset, 8);
		std::memcpy(de + kShardDirOffPayloadBytes, &payloadBytes, 8);
		std::memcpy(de + kShardDirOffValueCount, &noteCount, 8);
	}

	const uint64_t totalBytes = (uint64_t)(out.size() - start);
	const uint64_t shardCount = (uint64_t)spans.size();
	const uint64_t zero = 0;
	uint8_t* ch = out.data() + start;
	std::memcpy(ch + kContainerOffShardCount, &shardCount, 8);
	std::memcpy(ch + kContainerOffBytes, &totalBytes, 8);
	std::memcpy(ch + kContainerOffReserved0, &zero, 8);
	std::memcpy(ch + kContainerOffReserved1, &zero, 8);
	containerBytes = totalBytes;
	return true;
}

static void writeFileHeader(std::vector<uint8_t>& out, const ContainerOffsets& c,
		uint64_t laneRange, uint64_t typeRange, uint64_t indexRange,
		uint64_t regularNoteCount, U128 totalNotes,
		uint64_t spamOffset, uint64_t spamBytes, uint64_t spamTrackCount,
		uint64_t totalBytes) {
	uint8_t* h = out.data();
	std::memcpy(h + kOffMagic, kMagic, kMagicBytes);
	h[kOffVersion] = (uint8_t)(kVersion & 0xFFu);
	h[kOffVersion + 1] = (uint8_t)((kVersion >> 8u) & 0xFFu);
	h[kOffHeaderBytes] = (uint8_t)(kHeaderBytes & 0xFFu);
	h[kOffHeaderBytes + 1] = (uint8_t)((kHeaderBytes >> 8u) & 0xFFu);
	const uint32_t zero = 0;
	std::memcpy(h + kOffFlags, &zero, 4);
	std::memcpy(h + kOffLaneRange, &laneRange, 8);
	std::memcpy(h + kOffLaneOffset, &c.laneOffset, 8);
	std::memcpy(h + kOffTypeRange, &typeRange, 8);
	std::memcpy(h + kOffTypeOffset, &c.typeOffset, 8);
	std::memcpy(h + kOffIndexRange, &indexRange, 8);
	std::memcpy(h + kOffIndexOffset, &c.indexOffset, 8);
	std::memcpy(h + kOffPositionsOffset, &c.positionsOffset, 8);
	std::memcpy(h + kOffRegularNoteCount, &regularNoteCount, 8);
	std::memcpy(h + kOffTotalNotesLo, &totalNotes.lo, 8);
	std::memcpy(h + kOffTotalNotesHi, &totalNotes.hi, 8);
	std::memcpy(h + kOffSpamOffset, &spamOffset, 8);
	std::memcpy(h + kOffSpamBytes, &spamBytes, 8);
	std::memcpy(h + kOffSpamTrackCount, &spamTrackCount, 8);
	std::memcpy(h + kOffTotalBytes, &totalBytes, 8);
	const uint64_t dataOffset = kHeaderBytes;
	std::memcpy(h + kOffDataOffset, &dataOffset, 8);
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
	std::stable_sort(tr.begin(), tr.end(),
			[](const SpamTrack& a, const SpamTrack& b) { return a.basePos < b.basePos; });
	if (!spamTrackArrayOrderOk(tr.data(), tr.size(), true)) return false;

	// Detect exact spam runs in the regular list that do not overlap any
	// explicit track. Overlapping or mixed regular notes stay literal.
	std::vector<DetectedRun> detected;
	detectSpamTracks(regular, detected);
	std::vector<Note> regularKept;
	regularKept.reserve(regular.size());
	size_t cursor = 0;
	for (const DetectedRun& run : detected) {
		const double runLast = spamTrackLastPos(run.track);
		bool overlaps = false;
		for (const SpamTrack& t : tr) {
			const double tLast = spamTrackLastPos(t);
			if (!(runLast < t.basePos || run.track.basePos > tLast)) {
				overlaps = true;
				break;
			}
		}
		if (overlaps) continue;
		for (size_t i = cursor; i < run.begin; ++i) regularKept.push_back(regular[i]);
		tr.push_back(run.track);
		cursor = run.end;
	}
	for (size_t i = cursor; i < regular.size(); ++i) regularKept.push_back(regular[i]);
	regular.swap(regularKept);
	if (!tr.empty()) {
		std::stable_sort(tr.begin(), tr.end(),
				[](const SpamTrack& a, const SpamTrack& b) { return a.basePos < b.basePos; });
		if (!spamTrackArrayOrderOk(tr.data(), tr.size(), true)) return false;
	}

	// Same-column regular notes strictly inside a spam span conflict; other
	// columns may overlap freely.
	for (const Note& n : regular) {
		for (const SpamTrack& t : tr) {
			if (n.pos < t.basePos) break;
			const double last = spamTrackLastPos(t);
			if (n.pos > t.basePos && n.pos < last && n.idx == t.idx && n.lane() == t.lane())
				return false;
		}
	}

	uint64_t laneRange = 1, typeRange = 1, indexRange = 1;
	for (const Note& n : regular) {
		const uint64_t lr = (uint64_t)n.lane() + 1ull;
		const uint64_t trr = (uint64_t)n.type() + 1ull;
		const uint64_t ir = (uint64_t)n.idx + 1ull;
		if (lr > laneRange) laneRange = lr;
		if (trr > typeRange) typeRange = trr;
		if (ir > indexRange) indexRange = ir;
	}

	std::vector<ShardSpan> spans;
	if (!buildShardSpans(regular, spans)) return false;

	const size_t maxSize = (std::numeric_limits<size_t>::max)();
	if (spans.size() > (maxSize - kHeaderBytes) / kShardHeaderBytes) return false;
	out.resize(kHeaderBytes, 0u);

	ContainerOffsets c;
	c.positionsOffset = (uint64_t)out.size();
	if (!writeContainer(out, kPositionPlane, regular, spans, c.positionsBytes)) { out.clear(); return false; }
	c.laneOffset = (uint64_t)out.size();
	if (!writeContainer(out, kLanePlane, regular, spans, c.laneBytes)) { out.clear(); return false; }
	c.typeOffset = (uint64_t)out.size();
	if (!writeContainer(out, kTypePlane, regular, spans, c.typeBytes)) { out.clear(); return false; }
	c.indexOffset = (uint64_t)out.size();
	if (!writeContainer(out, kIndexPlane, regular, spans, c.indexBytes)) { out.clear(); return false; }

	const uint64_t spamOffset = (uint64_t)out.size();
	if (tr.size() > (maxSize - kSpamHeaderBytes) / kSpamTrackBytes) { out.clear(); return false; }
	putU64(out, (uint64_t)tr.size());
	putU64(out, 0ull);
	for (const SpamTrack& t : tr) {
		putU64(out, dblBits(t.basePos));
		putU64(out, dblBits(t.step));
		putU64(out, dblBits(t.dur));
		putU64(out, t.count);
		putU64(out, spamTrackKindWord(t));
	}
	const uint64_t spamBytes = (uint64_t)out.size() - spamOffset;
	const uint64_t totalBytes = (uint64_t)out.size();

	U128 totalNotes((uint64_t)regular.size());
	for (const SpamTrack& t : tr) totalNotes += U128(t.count);
	writeFileHeader(out, c, laneRange, typeRange, indexRange,
			(uint64_t)regular.size(), totalNotes,
			spamOffset, spamBytes, (uint64_t)tr.size(), totalBytes);
	return true;
}

bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out) {
	out.clear();
	std::vector<Note> notes;
	notes.reserve(in.size());
	for (Note n : in) {
		if (!normalizeNote(n)) return false;
		notes.push_back(n);
	}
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
