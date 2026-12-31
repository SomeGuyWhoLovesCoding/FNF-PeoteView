#include "include/chart_format.h"

#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cstdio>

namespace tfvc {

void SegmentBuilder::reset() {
	started_ = false;
	startUs_ = U128();
	lastPos_ = U128();
	noteCount_ = U128();
	runs_.clear();
}

bool SegmentBuilder::appendChunks(uint64_t count, uint64_t deltaUs, uint64_t durUs) {
	if (count == 0ull) return true;
	const uint64_t maxRun = (uint64_t)kInnerRunMax;
	if (!runs_.empty()) {
		OuterRun& back = runs_.back();
		if (back.count < (uint32_t)maxRun && back.deltaUs == deltaUs && back.durUs == durUs) {
			if (back.repeat != 1ull) return false;
			const uint64_t space = maxRun - (uint64_t)back.count;
			const uint64_t take = count < space ? count : space;
			back.count = (uint32_t)((uint64_t)back.count + take);
			count -= take;
			if ((uint64_t)back.count == maxRun && runs_.size() >= 2ull) {
				OuterRun& prev = runs_[runs_.size() - 2ull];
				OuterRun& last = runs_.back();
				if (prev.count == (uint32_t)maxRun && prev.deltaUs == deltaUs && prev.durUs == durUs) {
					if (prev.repeat > (std::numeric_limits<uint64_t>::max)() - last.repeat) return false;
					prev.repeat += last.repeat;
					runs_.pop_back();
				}
			}
		}
	}
	if (count == 0ull) return true;
	const uint64_t full = count / maxRun;
	const uint32_t rem = (uint32_t)(count % maxRun);
	if (full > 0ull) {
		if (!runs_.empty()) {
			OuterRun& back = runs_.back();
			if (back.count == (uint32_t)maxRun && back.deltaUs == deltaUs && back.durUs == durUs) {
				if (back.repeat > (std::numeric_limits<uint64_t>::max)() - full) return false;
				back.repeat += full;
			} else {
				OuterRun r;
				r.repeat = full;
				r.count = (uint32_t)maxRun;
				r.deltaUs = deltaUs;
				r.durUs = durUs;
				runs_.push_back(r);
			}
		} else {
			OuterRun r;
			r.repeat = full;
			r.count = (uint32_t)maxRun;
			r.deltaUs = deltaUs;
			r.durUs = durUs;
			runs_.push_back(r);
		}
	}
	if (rem > 0u) {
		OuterRun r;
		r.repeat = 1ull;
		r.count = rem;
		r.deltaUs = deltaUs;
		r.durUs = durUs;
		runs_.push_back(r);
	}
	return true;
}

bool SegmentBuilder::appendRun(const U128& firstUs, uint64_t deltaUs, uint64_t durUs, uint64_t count) {
	if (count == 0ull) return true;
	SegmentBuilder backup = *this;
	if (!started_) {
		reset();
		started_ = true;
		startUs_ = firstUs;
		lastPos_ = firstUs;
		noteCount_ = u128From(count);
		if (!appendChunks(1ull, 0ull, durUs)) {
			*this = backup;
			return false;
		}
		if (count > 1ull) {
			if (!appendChunks(count - 1ull, deltaUs, durUs)) {
				*this = backup;
				return false;
			}
			U128 span;
			if (!u128Mul(u128From(count - 1ull), deltaUs, span)) {
				*this = backup;
				return false;
			}
			U128 endPos;
			if (!u128Add(firstUs, span, endPos)) {
				*this = backup;
				return false;
			}
			lastPos_ = endPos;
		}
		return true;
	}
	if (u128Cmp(firstUs, lastPos_) < 0) return false;
	U128 d;
	if (!u128Sub(firstUs, lastPos_, d) || !u128FitsU64(d)) return false;
	U128 newNoteCount;
	if (!u128Add(noteCount_, u128From(count), newNoteCount)) return false;
	if (!appendChunks(1ull, d.lo, durUs)) {
		*this = backup;
		return false;
	}
	U128 newLast = firstUs;
	if (count > 1ull) {
		if (!appendChunks(count - 1ull, deltaUs, durUs)) {
			*this = backup;
			return false;
		}
		U128 span;
		if (!u128Mul(u128From(count - 1ull), deltaUs, span)) {
			*this = backup;
			return false;
		}
		if (!u128Add(firstUs, span, newLast)) {
			*this = backup;
			return false;
		}
	}
	lastPos_ = newLast;
	noteCount_ = newNoteCount;
	return true;
}

bool SegmentBuilder::appendNote(const U128& posUs, uint64_t durUs) {
	return appendRun(posUs, 0ull, durUs, 1ull);
}

bool SegmentBuilder::finish(std::vector<uint8_t>& out) const {
	out.clear();
	if (!started_ || runs_.empty()) return false;
	std::vector<uint8_t> payload;
	U128 innerBytes;
	U128 logicalBytes;
	if (noteCount_.hi != 0ull && (noteCount_.hi >> 60) != 0ull) return false;
	if (!u128Mul16(noteCount_, logicalBytes)) return false;
	for (const OuterRun& r : runs_) {
		if (r.repeat == 0ull || r.count == 0u || r.count > kInnerRunMax) return false;
		std::vector<uint8_t> blob;
		putVar(blob, (uint64_t)r.count);
		putVar(blob, r.deltaUs);
		putVar(blob, r.durUs);
		putVar(payload, r.repeat);
		putVar(payload, (uint64_t)blob.size());
		payload.insert(payload.end(), blob.begin(), blob.end());
		U128 blk;
		if (!u128Mul(u128From(r.repeat), (uint64_t)blob.size(), blk)) return false;
		U128 sum;
		if (!u128Add(innerBytes, blk, sum)) return false;
		innerBytes = sum;
	}
	if ((uint64_t)payload.size() > (std::numeric_limits<uint64_t>::max)()) return false;
	if (payload.size() > (size_t)(std::numeric_limits<uint64_t>::max)() - (size_t)kSegmentHeaderBytes) return false;
	out.assign((size_t)kSegmentHeaderBytes, 0u);
	std::memcpy(out.data(), kSegMagic, 4);
	uint16_t ver = kVersion;
	uint16_t hb = (uint16_t)kSegmentHeaderBytes;
	std::memcpy(out.data() + kSegOffVersion, &ver, 2);
	std::memcpy(out.data() + kSegOffHeaderBytes, &hb, 2);
	putU32(out.data() + kSegOffFlags, 0u);
	out[kSegOffInnerAlgo] = kInnerAlgo;
	out[kSegOffOuterAlgo] = kOuterAlgo;
	out[kSegOffVarint] = kVarintKind;
	out[kSegOffReserved] = 0u;
	putU64(out.data() + kSegOffStartUs, startUs_.lo);
	putU64(out.data() + kSegOffStartUs + 8, startUs_.hi);
	putU64(out.data() + kSegOffNoteCount, noteCount_.lo);
	putU64(out.data() + kSegOffNoteCount + 8, noteCount_.hi);
	putU64(out.data() + kSegOffLogicalBytes, logicalBytes.lo);
	putU64(out.data() + kSegOffLogicalBytes + 8, logicalBytes.hi);
	putU64(out.data() + kSegOffInnerBytes, innerBytes.lo);
	putU64(out.data() + kSegOffInnerBytes + 8, innerBytes.hi);
	putU64(out.data() + kSegOffPayloadBytes, (uint64_t)payload.size());
	putU32(out.data() + kSegOffOuterRuns, (uint32_t)runs_.size());
	putU32(out.data() + kSegOffChecksum, crc32(payload.data(), payload.size()));
	out.insert(out.end(), payload.begin(), payload.end());
	return true;
}

bool SegmentBuilder::loadState(const SegmentInfo& info, const std::vector<SegmentRun>& runs, uint32_t innerRunMax) {
	if (innerRunMax != kInnerRunMax || runs.empty()) return false;
	reset();
	started_ = true;
	startUs_ = info.startUs;
	lastPos_ = info.endUs;
	noteCount_ = info.noteCount;
	for (const SegmentRun& r : runs) {
		if (r.repeat == 0ull || r.count == 0u || r.count > kInnerRunMax) {
			reset();
			return false;
		}
		OuterRun o;
		o.repeat = r.repeat;
		o.count = r.count;
		o.deltaUs = r.deltaUs;
		o.durUs = r.durUs;
		runs_.push_back(o);
	}
	if (runs_.size() != (size_t)info.outerRuns) {
		reset();
		return false;
	}
	return true;
}

ChartBuilder::ChartBuilder(const EncodeOptions& options) {
	segmentRunMax_ = options.segmentRunMax == 0u ? 1u : options.segmentRunMax;
}

bool ChartBuilder::appendRun(const NoteRunSpec& spec) {
	if (spec.count == 0ull) return true;
	if (spec.lane > kMaxLane || spec.type > kMaxType) return false;
	LeafKey key;
	key.lane = spec.lane;
	key.type = spec.type;
	key.index = spec.index;
	auto it = leaves_.find(key);
	if (it == leaves_.end()) {
		LeafState st;
		st.lane = spec.lane;
		st.type = spec.type;
		st.index = spec.index;
		it = leaves_.emplace(key, std::move(st)).first;
	}
	LeafState& leaf = it->second;
	if (leaf.current.started() && leaf.current.outerRunCount() >= (size_t)segmentRunMax_) {
		std::vector<uint8_t> bytes;
		if (!leaf.current.finish(bytes)) return false;
		leaf.finished.push_back(std::move(bytes));
		leaf.current.reset();
	}
	if (!leaf.current.appendRun(spec.firstUs, spec.deltaUs, spec.durUs, spec.count)) return false;
	U128 sumNotes;
	if (!u128Add(leaf.noteCount, u128From(spec.count), sumNotes)) return false;
	leaf.noteCount = sumNotes;
	leaf.lastPos = leaf.current.lastPos();
	return true;
}

bool ChartBuilder::appendNote(uint32_t lane, uint32_t type, uint32_t index, const U128& posUs, uint64_t durUs) {
	NoteRunSpec s;
	s.lane = lane;
	s.type = type;
	s.index = index;
	s.firstUs = posUs;
	s.deltaUs = 0ull;
	s.durUs = durUs;
	s.count = 1ull;
	return appendRun(s);
}

U128 ChartBuilder::totalNotes() const {
	U128 total;
	for (const auto& kv : leaves_) {
		U128 sum;
		if (!u128Add(total, kv.second.noteCount, sum)) return U128();
		total = sum;
	}
	return total;
}

uint64_t ChartBuilder::segmentCount() const {
	uint64_t total = 0;
	for (const auto& kv : leaves_) {
		total += (uint64_t)kv.second.finished.size();
		if (kv.second.current.started()) ++total;
	}
	return total;
}

static void putU16(std::vector<uint8_t>& out, uint16_t v) {
	out.push_back((uint8_t)(v & 0xFFu));
	out.push_back((uint8_t)((v >> 8) & 0xFFu));
}

static void addDictEntry(std::vector<uint8_t>& out, const char* key, const char* value) {
	const size_t klen = std::strlen(key);
	const size_t vlen = std::strlen(value);
	putU16(out, (uint16_t)klen);
	putU16(out, (uint16_t)vlen);
	out.insert(out.end(), key, key + klen);
	out.insert(out.end(), value, value + vlen);
}

static bool ensureDir(const std::filesystem::path& p) {
	std::error_code ec;
	if (std::filesystem::exists(p, ec)) {
		if (ec || !std::filesystem::is_directory(p, ec) || ec) return false;
		return true;
	}
	std::filesystem::create_directories(p, ec);
	return !ec;
}

static bool writeBytes(const std::filesystem::path& p, const void* data, size_t size) {
	std::ofstream out(p, std::ios::binary | std::ios::trunc);
	if (!out) return false;
	if (size > 0u) out.write(reinterpret_cast<const char*>(data), (std::streamsize)size);
	const bool ok = out.good();
	out.close();
	return ok;
}

bool ChartBuilder::writeDir(const std::string& root) const {
	std::map<LeafKey, std::vector<std::vector<uint8_t>>> leafSegments;
	uint32_t laneCount = 0;
	uint32_t typeCount = 0;
	uint32_t indexCount = 0;
	uint64_t segCount = 0;
	U128 totalNotes;
	uint32_t prevLane = 0xFFFFFFFFu;
	uint32_t prevType = 0xFFFFFFFFu;
	uint64_t segBytes = 0;
	for (const auto& kv : leaves_) {
		std::vector<std::vector<uint8_t>> segs = kv.second.finished;
		if (kv.second.current.started()) {
			std::vector<uint8_t> bytes;
			if (!kv.second.current.finish(bytes)) return false;
			segs.push_back(std::move(bytes));
		}
		if (segs.empty()) continue;
		if (kv.first.lane != prevLane) {
			++laneCount;
			prevLane = kv.first.lane;
			prevType = 0xFFFFFFFFu;
			++typeCount;
			prevType = kv.first.type;
		} else if (kv.first.type != prevType) {
			++typeCount;
			prevType = kv.first.type;
		}
		++indexCount;
		for (const auto& s : segs) {
			if ((uint64_t)s.size() > (std::numeric_limits<uint64_t>::max)() - segBytes) return false;
			segBytes += (uint64_t)s.size();
			++segCount;
		}
		U128 sum;
		if (!u128Add(totalNotes, kv.second.noteCount, sum)) return false;
		totalNotes = sum;
		leafSegments.emplace(kv.first, std::move(segs));
	}

	std::vector<uint8_t> dictPayload;
	addDictEntry(dictPayload, "format", "tfvc");
	addDictEntry(dictPayload, "position", "microsecond-delta");
	addDictEntry(dictPayload, "inner", "delta-run-v1");
	addDictEntry(dictPayload, "outer", "coding-run-v1");
	addDictEntry(dictPayload, "tree", "lane/type/index");
	addDictEntry(dictPayload, "logical-record", "delta_u64+duration_u64");
	if (dictPayload.size() > (size_t)(std::numeric_limits<uint32_t>::max)()) return false;
	U128 logicalBytes;
	if (!u128Mul16(totalNotes, logicalBytes)) return false;
	const uint64_t dictFileBytes = (uint64_t)kDictionaryHeaderBytes + (uint64_t)dictPayload.size();
	if (segBytes > (std::numeric_limits<uint64_t>::max)() - dictFileBytes) return false;
	const uint64_t physicalBytes = dictFileBytes + segBytes;

	std::filesystem::path rootPath(root);
	std::error_code ec;
	if (std::filesystem::exists(rootPath, ec)) {
		if (ec || !std::filesystem::is_directory(rootPath, ec) || ec) return false;
		std::filesystem::directory_iterator it(rootPath, ec);
		if (ec) return false;
		std::vector<std::filesystem::path> old;
		for (const auto& entry : it) old.push_back(entry.path());
		for (const auto& p : old) {
			std::filesystem::remove_all(p, ec);
			if (ec) return false;
		}
	} else {
		std::filesystem::create_directories(rootPath, ec);
		if (ec) return false;
	}

	for (const auto& kv : leafSegments) {
		const LeafKey& key = kv.first;
		const std::filesystem::path laneDir = rootPath / std::to_string(key.lane);
		const std::filesystem::path typeDir = laneDir / std::to_string(key.type);
		const std::filesystem::path indexDir = typeDir / std::to_string(key.index);
		if (!ensureDir(laneDir) || !ensureDir(typeDir) || !ensureDir(indexDir)) return false;
		for (size_t i = 0; i < kv.second.size(); ++i) {
			const std::filesystem::path segPath = indexDir / (std::to_string(i) + ".seg");
			if (!writeBytes(segPath, kv.second[i].data(), kv.second[i].size())) return false;
		}
	}

	std::vector<uint8_t> dict((size_t)kDictionaryHeaderBytes, 0u);
	std::memcpy(dict.data(), kDictMagic, 4);
	uint16_t ver = kVersion;
	uint16_t hb = (uint16_t)kDictionaryHeaderBytes;
	std::memcpy(dict.data() + kDictOffVersion, &ver, 2);
	std::memcpy(dict.data() + kDictOffHeaderBytes, &hb, 2);
	putU32(dict.data() + kDictOffFlags, 0u);
	dict[kDictOffInnerAlgo] = kInnerAlgo;
	dict[kDictOffOuterAlgo] = kOuterAlgo;
	dict[kDictOffVarint] = kVarintKind;
	dict[kDictOffReserved] = 0u;
	putU64(dict.data() + kDictOffTotalNotes, totalNotes.lo);
	putU64(dict.data() + kDictOffTotalNotes + 8, totalNotes.hi);
	putU64(dict.data() + kDictOffLogicalBytes, logicalBytes.lo);
	putU64(dict.data() + kDictOffLogicalBytes + 8, logicalBytes.hi);
	putU64(dict.data() + kDictOffSegmentCount, segCount);
	putU64(dict.data() + kDictOffPhysicalBytes, physicalBytes);
	putU32(dict.data() + kDictOffLaneCount, laneCount);
	putU32(dict.data() + kDictOffTypeCount, typeCount);
	putU32(dict.data() + kDictOffIndexCount, indexCount);
	putU32(dict.data() + kDictOffDictBytes, (uint32_t)dictPayload.size());
	putU32(dict.data() + kDictOffInnerRunMax, kInnerRunMax);
	putU32(dict.data() + kDictOffSegmentRunMax, segmentRunMax_);
	putU32(dict.data() + kDictOffReserved2, 0u);
	putU32(dict.data() + kDictOffReserved3, 0u);
	dict.insert(dict.end(), dictPayload.begin(), dictPayload.end());
	if (!writeBytes(rootPath / "dictionary.bin", dict.data(), dict.size())) return false;
	return true;
}

static bool secToUs(double sec, U128& out) {
	if (!(sec > 0.0) || !std::isfinite(sec)) sec = 0.0;
	const double us = sec * 1000000.0;
	if (!std::isfinite(us) || us < 0.0 || us > 18446744073709551615.0) return false;
	out = u128From((uint64_t)std::llround(us));
	return true;
}

static bool durMsToUs(double durMs, uint64_t& out) {
	if (!(durMs > 0.0) || !std::isfinite(durMs)) durMs = 0.0;
	const double us = durMs * 1000.0;
	if (!std::isfinite(us) || us < 0.0 || us > 18446744073709551615.0) return false;
	out = (uint64_t)std::llround(us);
	return true;
}

bool encodeChartDir(const std::string& root, const std::vector<Note>& notes, const EncodeOptions& options) {
	ChartBuilder builder(options);
	std::vector<Note> sorted;
	sorted.reserve(notes.size());
	for (Note n : notes) {
		if (!(n.pos > 0.0) || !std::isfinite(n.pos)) n.pos = 0.0;
		if (!(n.dur > 0.0) || !std::isfinite(n.dur)) n.dur = 0.0;
		if (n.idx == 0xFFFFFFFFu) return false;
		if (n.lane() > kMaxLane || n.type() > kMaxType) return false;
		sorted.push_back(n);
	}
	std::stable_sort(sorted.begin(), sorted.end(), [](const Note& a, const Note& b) {
		if (a.lane() != b.lane()) return a.lane() < b.lane();
		if (a.type() != b.type()) return a.type() < b.type();
		if (a.idx != b.idx) return a.idx < b.idx;
		return a.pos < b.pos;
	});
	for (const Note& n : sorted) {
		U128 posUs;
		uint64_t durUs = 0;
		if (!secToUs(n.pos, posUs) || !durMsToUs(n.dur, durUs)) return false;
		if (!builder.appendNote(n.lane(), n.type(), n.idx, posUs, durUs)) return false;
	}
	return builder.writeDir(root);
}

bool encodeRunsToDir(const std::string& root, const std::vector<NoteRunSpec>& runs, const EncodeOptions& options) {
	ChartBuilder builder(options);
	for (const NoteRunSpec& r : runs) {
		if (!builder.appendRun(r)) return false;
	}
	return builder.writeDir(root);
}

bool appendRunToSegment(std::vector<uint8_t>& segmentBytes, const U128& firstUs, uint64_t deltaUs, uint64_t durUs, uint64_t count) {
	std::vector<SegmentRun> runs;
	SegmentInfo info;
	if (!decodeSegmentRuns(segmentBytes.data(), segmentBytes.size(), runs, &info)) return false;
	SegmentBuilder builder;
	if (!builder.loadState(info, runs, kInnerRunMax)) return false;
	if (!builder.appendRun(firstUs, deltaUs, durUs, count)) return false;
	std::vector<uint8_t> out;
	if (!builder.finish(out)) return false;
	segmentBytes.swap(out);
	return true;
}

}
