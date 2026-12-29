#include "include/chart_format.h"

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

static void sortByPos(std::vector<Note>& notes) {
	for (size_t i = 1; i < notes.size(); ++i) {
		if (notes[i].pos < notes[i - 1].pos) {
			std::stable_sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
			return;
		}
	}
}

static inline void normalizeNote(Note& n) {
	n.pos = normPos(n.pos);
	n.dur = normDur(n.dur);
}

static bool encodeShardSorted(const Note* sorted, size_t count, std::vector<uint8_t>& out,
		size_t outBase, ShardStats* statsOut) {
	if (count > 0xFFFFFFFFull) return false;
	const uint64_t totalBytes = shardPayloadBytes((uint64_t)count);
	if (outBase > (size_t)(~(uint64_t)0) - (size_t)totalBytes) return false;
	out.resize(outBase + (size_t)totalBytes);
	uint8_t* const base = out.data() + outBase;
	const uint32_t count32 = (uint32_t)count;
	const uint32_t reserved = 0u;
	const double firstPos = count ? sorted[0].pos : 0.0;
	const double lastPos = count ? sorted[count - 1].pos : 0.0;
	const uint64_t marker = kShardMarker;
	std::memcpy(base + 0, &count32, 4);
	std::memcpy(base + 4, &reserved, 4);
	std::memcpy(base + 8, &firstPos, 8);
	std::memcpy(base + 16, &lastPos, 8);
	std::memcpy(base + kShardHeaderBytes, &marker, 8);
	if (count) std::memcpy(base + kShardPrefixBytes, sorted, count * sizeof(Note));
	if (statsOut) {
		ShardStats st;
		st.noteCount = count32;
		st.firstPos = firstPos;
		st.lastPos = lastPos;
		*statsOut = st;
	}
	return true;
}

bool encodeShard(const Note* notes, size_t count, std::vector<uint8_t>& out,
		ShardStats* statsOut) {
	out.clear();
	if (count > 0xFFFFFFFFull) return false;
	if (count && !notes) return false;
	g_workNotes.resize(count);
	for (size_t i = 0; i < count; ++i) {
		Note n = notes[i];
		normalizeNote(n);
		g_workNotes[i] = n;
	}
	sortByPos(g_workNotes);
	return encodeShardSorted(g_workNotes.data(), g_workNotes.size(), out, 0u, statsOut);
}

static void putFileHeader(uint8_t* p, uint32_t shardCount,
		uint64_t totalNotes, uint64_t dataOffset, uint64_t totalBytes) {
	std::memcpy(p, kMagic, 4);
	p[4] = (uint8_t)(kVersion & 0xFFu);
	p[5] = (uint8_t)((kVersion >> 8u) & 0xFFu);
	p[6] = (uint8_t)(kHeaderBytes & 0xFFu);
	p[7] = (uint8_t)((kHeaderBytes >> 8u) & 0xFFu);
	const uint32_t zero = 0u;
	const uint32_t dirBytes = kDirEntryBytes;
	std::memcpy(p + 8, &zero, 4);
	std::memcpy(p + 12, &shardCount, 4);
	std::memcpy(p + 16, &dirBytes, 4);
	std::memcpy(p + 20, &zero, 4);
	std::memcpy(p + 24, &totalNotes, 8);
	std::memcpy(p + 32, &dataOffset, 8);
	std::memcpy(p + 40, &totalBytes, 8);
}

bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out) {
	out.clear();
	std::vector<Note>& notes = g_workNotes;
	notes.assign(in.begin(), in.end());
	for (Note& n : notes) normalizeNote(n);
	sortByPos(notes);
	static thread_local std::vector<size_t> shardEnds;
	shardEnds.clear();
	if (!notes.empty()) {
		const size_t plannedShards = (notes.size() + kShardNoteBudget - 1) / kShardNoteBudget;
		const size_t perShard = (notes.size() + plannedShards - 1) / plannedShards;
		size_t i = 0;
		while (i < notes.size()) {
			size_t j = std::min(notes.size(), i + perShard);
			while (j < notes.size() && notes[j].pos == notes[j - 1].pos) ++j;
			shardEnds.push_back(j);
			i = j;
		}
	}
	const size_t shardCount = shardEnds.size();
	if (shardCount > 0xFFFFFFFFull) return false;
	const uint64_t dataOffset = (uint64_t)kHeaderBytes + (uint64_t)shardCount * kDirEntryBytes;
	out.resize((size_t)dataOffset);
	uint64_t totalNotes = 0;
	size_t begin = 0;
	for (size_t s = 0; s < shardCount; ++s) {
		const size_t end = shardEnds[s];
		const size_t payloadOffset = out.size();
		ShardStats st;
		if (!encodeShardSorted(notes.data() + begin, end - begin, out, payloadOffset, &st)) {
			out.clear();
			return false;
		}
		uint8_t* de = out.data() + kHeaderBytes + s * kDirEntryBytes;
		const int64_t sec = secondOf(st.firstPos);
		const uint64_t noteCount = st.noteCount;
		const uint64_t payloadOffset64 = (uint64_t)payloadOffset;
		const uint64_t payloadBytes = (uint64_t)out.size() - payloadOffset64;
		const double firstPos = st.firstPos;
		const double lastPos = st.lastPos;
		std::memcpy(de + 0, &sec, 8);
		std::memcpy(de + 8, &noteCount, 8);
		std::memcpy(de + 16, &payloadOffset64, 8);
		std::memcpy(de + 24, &payloadBytes, 8);
		std::memcpy(de + 32, &firstPos, 8);
		std::memcpy(de + 40, &lastPos, 8);
		totalNotes += st.noteCount;
		begin = end;
	}
	const uint64_t totalBytes = (uint64_t)out.size();
	putFileHeader(out.data(), (uint32_t)shardCount, totalNotes, dataOffset, totalBytes);
	return true;
}

}
