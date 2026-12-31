#include "include/chart_format.h"

#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cstdio>
#include <set>

namespace tfvc {

static bool readU16(const uint8_t* p, uint16_t& v) {
	v = (uint16_t)p[0] | ((uint16_t)p[1] << 8);
	return true;
}

struct ParsedSegment {
	SegmentInfo info;
	std::vector<SegmentRun> runs;
};

static bool parseSegmentInternal(const uint8_t* data, size_t size, ParsedSegment& out) {
	out = ParsedSegment();
	if (!data || size < (size_t)kSegmentHeaderBytes) return false;
	if (std::memcmp(data, kSegMagic, 4) != 0) return false;
	uint16_t ver = 0, hb = 0;
	readU16(data + kSegOffVersion, ver);
	readU16(data + kSegOffHeaderBytes, hb);
	if (ver != kVersion || hb != (uint16_t)kSegmentHeaderBytes) return false;
	if (getU32(data + kSegOffFlags) != 0u) return false;
	if (data[kSegOffInnerAlgo] != kInnerAlgo || data[kSegOffOuterAlgo] != kOuterAlgo) return false;
	if (data[kSegOffVarint] != kVarintKind || data[kSegOffReserved] != 0u) return false;
	SegmentInfo info;
	info.startUs.lo = getU64(data + kSegOffStartUs);
	info.startUs.hi = getU64(data + kSegOffStartUs + 8);
	info.noteCount.lo = getU64(data + kSegOffNoteCount);
	info.noteCount.hi = getU64(data + kSegOffNoteCount + 8);
	info.logicalBytes.lo = getU64(data + kSegOffLogicalBytes);
	info.logicalBytes.hi = getU64(data + kSegOffLogicalBytes + 8);
	info.innerBytes.lo = getU64(data + kSegOffInnerBytes);
	info.innerBytes.hi = getU64(data + kSegOffInnerBytes + 8);
	info.payloadBytes = getU64(data + kSegOffPayloadBytes);
	info.outerRuns = getU32(data + kSegOffOuterRuns);
	info.checksum = getU32(data + kSegOffChecksum);
	if (info.payloadBytes != (uint64_t)(size - (size_t)kSegmentHeaderBytes)) return false;
	if (u128Zero(info.noteCount) || info.outerRuns == 0u) return false;
	U128 expectLogical;
	if (!u128Mul16(info.noteCount, expectLogical)) return false;
	if (u128Cmp(expectLogical, info.logicalBytes) != 0) return false;
	const uint8_t* payload = data + kSegmentHeaderBytes;
	if (crc32(payload, (size_t)info.payloadBytes) != info.checksum) return false;
	size_t pos = (size_t)kSegmentHeaderBytes;
	const size_t end = size;
	U128 totalNotes;
	U128 innerBytes;
	U128 curPos = info.startUs;
	uint32_t runCount = 0;
	bool havePrev = false;
	OuterRun prev;
	while (pos < end) {
		uint64_t repeat = 0, blobLen = 0;
		if (!getVar(data, end, pos, repeat) || repeat == 0ull) return false;
		if (!getVar(data, end, pos, blobLen) || blobLen == 0ull || blobLen > 30ull) return false;
		if (blobLen > (uint64_t)(end - pos)) return false;
		const size_t blobEnd = pos + (size_t)blobLen;
		size_t bp = pos;
		uint64_t count64 = 0, deltaUs = 0, durUs = 0;
		if (!getVar(data, blobEnd, bp, count64)) return false;
		if (!getVar(data, blobEnd, bp, deltaUs)) return false;
		if (!getVar(data, blobEnd, bp, durUs)) return false;
		if (bp != blobEnd) return false;
		if (count64 == 0ull || count64 > (uint64_t)kInnerRunMax) return false;
		const uint32_t count = (uint32_t)count64;
		if (repeat > 1ull && count < kInnerRunMax) return false;
		if (runCount == 0u && deltaUs != 0ull) return false;
		if (havePrev) {
			if (prev.count == count && prev.deltaUs == deltaUs && prev.durUs == durUs) return false;
			if (prev.count < kInnerRunMax && prev.deltaUs == deltaUs && prev.durUs == durUs) return false;
		}
		U128 notes;
		if (!u128Mul(u128From(repeat), (uint64_t)count, notes)) return false;
		U128 sum;
		if (!u128Add(totalNotes, notes, sum)) return false;
		totalNotes = sum;
		U128 blk;
		if (!u128Mul(u128From(repeat), (uint64_t)blobLen, blk)) return false;
		if (!u128Add(innerBytes, blk, sum)) return false;
		innerBytes = sum;
		U128 firstPos;
		if (!u128Add(curPos, u128From(deltaUs), firstPos)) return false;
		U128 span;
		U128 lastPos = firstPos;
		if (u128Cmp(notes, u128From(1ull)) > 0) {
			U128 nMinus1;
			if (!u128Sub(notes, u128From(1ull), nMinus1)) return false;
			if (!u128Mul(nMinus1, deltaUs, span)) return false;
			if (!u128Add(firstPos, span, lastPos)) return false;
		}
		curPos = lastPos;
		SegmentRun r;
		r.repeat = repeat;
		r.count = count;
		r.deltaUs = deltaUs;
		r.durUs = durUs;
		out.runs.push_back(r);
		prev.repeat = repeat;
		prev.count = count;
		prev.deltaUs = deltaUs;
		prev.durUs = durUs;
		havePrev = true;
		++runCount;
		pos = blobEnd;
	}
	if (pos != end) return false;
	if (runCount != info.outerRuns) return false;
	if (u128Cmp(totalNotes, info.noteCount) != 0) return false;
	if (u128Cmp(innerBytes, info.innerBytes) != 0) return false;
	info.endUs = curPos;
	out.info = info;
	return true;
}

bool decodeSegmentRuns(const uint8_t* data, size_t size, std::vector<SegmentRun>& runs, SegmentInfo* info) {
	ParsedSegment ps;
	if (!parseSegmentInternal(data, size, ps)) return false;
	runs.swap(ps.runs);
	if (info) *info = ps.info;
	return true;
}

bool summarizeSegment(const uint8_t* data, size_t size, SegmentInfo& info) {
	ParsedSegment ps;
	if (!parseSegmentInternal(data, size, ps)) return false;
	info = ps.info;
	return true;
}

bool streamSegmentRuns(const uint8_t* data, size_t size, const std::function<bool(const StreamRun&)>& cb, SegmentInfo* info) {
	ParsedSegment ps;
	if (!parseSegmentInternal(data, size, ps)) return false;
	if (info) *info = ps.info;
	U128 curPos = ps.info.startUs;
	U128 startIndex;
	for (const SegmentRun& r : ps.runs) {
		U128 notes;
		if (!u128Mul(u128From(r.repeat), (uint64_t)r.count, notes)) return false;
		U128 firstPos;
		if (!u128Add(curPos, u128From(r.deltaUs), firstPos)) return false;
		U128 nMinus1;
		U128 span;
		U128 lastPos = firstPos;
		if (u128Cmp(notes, u128From(1ull)) > 0) {
			if (!u128Sub(notes, u128From(1ull), nMinus1)) return false;
			if (!u128Mul(nMinus1, r.deltaUs, span)) return false;
			if (!u128Add(firstPos, span, lastPos)) return false;
		}
		StreamRun sr;
		sr.repeat = r.repeat;
		sr.count = r.count;
		sr.deltaUs = r.deltaUs;
		sr.durUs = r.durUs;
		sr.notes = notes;
		sr.startIndex = startIndex;
		sr.firstPosUs = firstPos;
		sr.lastPosUs = lastPos;
		if (cb) {
			if (!cb(sr)) return false;
		}
		U128 nextIndex;
		if (!u128Add(startIndex, notes, nextIndex)) return false;
		startIndex = nextIndex;
		curPos = lastPos;
	}
	return u128Cmp(startIndex, ps.info.noteCount) == 0;
}

static double u128ToSeconds(const U128& us) {
	const long double v = (long double)us.lo + (long double)us.hi * 18446744073709551616.0L;
	return (double)(v / 1000000.0L);
}

bool decodeSegment(const uint8_t* data, size_t size, std::vector<Note>& out, uint64_t maxNotes, SegmentInfo* info) {
	out.clear();
	ParsedSegment ps;
	if (!parseSegmentInternal(data, size, ps)) return false;
	if (info) *info = ps.info;
	if (ps.info.noteCount.hi != 0ull || ps.info.noteCount.lo > maxNotes) return false;
	if (ps.info.noteCount.lo > (uint64_t)((std::numeric_limits<size_t>::max)() / sizeof(Note))) return false;
	out.reserve((size_t)ps.info.noteCount.lo);
	U128 curPos = ps.info.startUs;
	for (const SegmentRun& r : ps.runs) {
		for (uint64_t rep = 0; rep < r.repeat; ++rep) {
			for (uint32_t i = 0; i < r.count; ++i) {
				U128 next;
				if (!u128Add(curPos, u128From(r.deltaUs), next)) {
					out.clear();
					return false;
				}
				curPos = next;
				Note n;
				n.pos = u128ToSeconds(curPos);
				n.dur = (double)r.durUs / 1000.0;
				out.push_back(n);
			}
		}
	}
	return (uint64_t)out.size() == ps.info.noteCount.lo;
}

static bool readFileBytes(const std::filesystem::path& p, std::vector<uint8_t>& out) {
	out.clear();
	std::ifstream in(p, std::ios::binary | std::ios::ate);
	if (!in) return false;
	const std::streamoff sz = in.tellg();
	if (sz < 0) return false;
	out.resize((size_t)sz);
	in.seekg(0, std::ios::beg);
	if (sz > 0) {
		in.read(reinterpret_cast<char*>(out.data()), sz);
		if (in.gcount() != sz) return false;
	}
	return true;
}

static bool parseCanonicalU32(const std::string& s, uint32_t& out) {
	if (s.empty() || s.size() > 10u) return false;
	if (s.size() > 1u && s[0] == '0') return false;
	uint64_t v = 0;
	for (char c : s) {
		if (c < '0' || c > '9') return false;
		v = v * 10ull + (uint64_t)(c - '0');
		if (v > 0xFFFFFFFFull) return false;
	}
	if (std::to_string((uint32_t)v) != s) return false;
	out = (uint32_t)v;
	return true;
}

struct DictInfo {
	U128 totalNotes;
	U128 logicalBytes;
	uint64_t segmentCount = 0;
	uint64_t physicalBytes = 0;
	uint32_t laneCount = 0;
	uint32_t typeCount = 0;
	uint32_t indexCount = 0;
	uint32_t innerRunMax = 0;
	uint32_t segmentRunMax = 0;
};

static bool parseDictionary(const std::vector<uint8_t>& bytes, DictInfo& d) {
	if (bytes.size() < (size_t)kDictionaryHeaderBytes) return false;
	const uint8_t* p = bytes.data();
	if (std::memcmp(p, kDictMagic, 4) != 0) return false;
	uint16_t ver = 0, hb = 0;
	readU16(p + kDictOffVersion, ver);
	readU16(p + kDictOffHeaderBytes, hb);
	if (ver != kVersion || hb != (uint16_t)kDictionaryHeaderBytes) return false;
	if (getU32(p + kDictOffFlags) != 0u) return false;
	if (p[kDictOffInnerAlgo] != kInnerAlgo || p[kDictOffOuterAlgo] != kOuterAlgo) return false;
	if (p[kDictOffVarint] != kVarintKind || p[kDictOffReserved] != 0u) return false;
	d.totalNotes.lo = getU64(p + kDictOffTotalNotes);
	d.totalNotes.hi = getU64(p + kDictOffTotalNotes + 8);
	d.logicalBytes.lo = getU64(p + kDictOffLogicalBytes);
	d.logicalBytes.hi = getU64(p + kDictOffLogicalBytes + 8);
	d.segmentCount = getU64(p + kDictOffSegmentCount);
	d.physicalBytes = getU64(p + kDictOffPhysicalBytes);
	d.laneCount = getU32(p + kDictOffLaneCount);
	d.typeCount = getU32(p + kDictOffTypeCount);
	d.indexCount = getU32(p + kDictOffIndexCount);
	const uint32_t dictBytes = getU32(p + kDictOffDictBytes);
	d.innerRunMax = getU32(p + kDictOffInnerRunMax);
	d.segmentRunMax = getU32(p + kDictOffSegmentRunMax);
	if (getU32(p + kDictOffReserved2) != 0u || getU32(p + kDictOffReserved3) != 0u) return false;
	if (d.innerRunMax != kInnerRunMax || d.segmentRunMax == 0u) return false;
	if ((uint64_t)dictBytes != (uint64_t)bytes.size() - (uint64_t)kDictionaryHeaderBytes) return false;
	U128 expectLogical;
	if (!u128Mul16(d.totalNotes, expectLogical)) return false;
	if (u128Cmp(expectLogical, d.logicalBytes) != 0) return false;
	const size_t end = bytes.size();
	size_t pos = (size_t)kDictionaryHeaderBytes;
	std::map<std::string, std::string> entries;
	while (pos < end) {
		if (end - pos < 4u) return false;
		const uint16_t klen = (uint16_t)p[pos] | ((uint16_t)p[pos + 1] << 8);
		const uint16_t vlen = (uint16_t)p[pos + 2] | ((uint16_t)p[pos + 3] << 8);
		pos += 4u;
		if (klen == 0u || (size_t)klen + (size_t)vlen > end - pos) return false;
		const std::string key(reinterpret_cast<const char*>(p + pos), klen);
		pos += klen;
		const std::string val(reinterpret_cast<const char*>(p + pos), vlen);
		pos += vlen;
		if (!entries.emplace(key, val).second) return false;
	}
	const struct { const char* k; const char* v; } expected[] = {
		{ "format", "tfvc" },
		{ "position", "microsecond-delta" },
		{ "inner", "delta-run-v1" },
		{ "outer", "coding-run-v1" },
		{ "tree", "lane/type/index" },
		{ "logical-record", "delta_u64+duration_u64" }
	};
	if (entries.size() != sizeof(expected) / sizeof(expected[0])) return false;
	for (const auto& e : expected) {
		auto it = entries.find(e.k);
		if (it == entries.end() || it->second != e.v) return false;
	}
	return pos == end;
}

struct LeafDir {
	uint32_t lane = 0;
	uint32_t type = 0;
	uint32_t index = 0;
	std::filesystem::path path;
};

static bool listNumberedDirs(const std::filesystem::path& dir, uint32_t maxVal, std::vector<std::pair<uint32_t, std::filesystem::path>>& out) {
	out.clear();
	std::error_code ec;
	std::filesystem::directory_iterator it(dir, ec);
	if (ec) return false;
	for (const auto& entry : it) {
		std::error_code ec2;
		const bool isDir = entry.is_directory(ec2);
		if (ec2 || !isDir) return false;
		uint32_t val = 0;
		if (!parseCanonicalU32(entry.path().filename().string(), val) || val > maxVal) return false;
		out.push_back({ val, entry.path() });
	}
	std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	for (size_t i = 1; i < out.size(); ++i)
		if (out[i].first == out[i - 1].first) return false;
	return true;
}

static bool listSegmentFiles(const std::filesystem::path& dir, std::vector<std::filesystem::path>& out) {
	out.clear();
	std::error_code ec;
	std::filesystem::directory_iterator it(dir, ec);
	if (ec) return false;
	std::vector<std::pair<uint64_t, std::filesystem::path>> found;
	for (const auto& entry : it) {
		std::error_code ec2;
		if (entry.is_directory(ec2) || ec2) return false;
		const std::string name = entry.path().filename().string();
		const std::string suffix = ".seg";
		if (name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) return false;
		const std::string stem = name.substr(0, name.size() - suffix.size());
		if (stem.empty() || (stem.size() > 1u && stem[0] == '0')) return false;
		uint64_t ord = 0;
		for (char c : stem) {
			if (c < '0' || c > '9') return false;
			const uint64_t digit = (uint64_t)(c - '0');
			if (ord > ((std::numeric_limits<uint64_t>::max)() - digit) / 10ull) return false;
			ord = ord * 10ull + digit;
		}
		if (std::to_string(ord) != stem) return false;
		found.push_back({ ord, entry.path() });
	}
	std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	if (found.empty()) return false;
	for (size_t i = 0; i < found.size(); ++i)
		if (found[i].first != (uint64_t)i) return false;
	for (const auto& f : found) out.push_back(f.second);
	return true;
}

static bool collectLeafDirs(const std::filesystem::path& root, std::vector<LeafDir>& leaves, uint32_t& laneCount, uint32_t& typeCount) {
	leaves.clear();
	laneCount = 0;
	typeCount = 0;
	std::vector<std::pair<uint32_t, std::filesystem::path>> lanes;
	std::error_code ec;
	std::filesystem::directory_iterator rootIt(root, ec);
	if (ec) return false;
	for (const auto& entry : rootIt) {
		std::error_code ec2;
		const bool isDir = entry.is_directory(ec2);
		if (ec2) return false;
		if (!isDir) continue;
		uint32_t val = 0;
		if (!parseCanonicalU32(entry.path().filename().string(), val) || val > kMaxLane) return false;
		lanes.push_back({ val, entry.path() });
	}
	std::sort(lanes.begin(), lanes.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	for (const auto& lane : lanes) {
		std::vector<std::pair<uint32_t, std::filesystem::path>> types;
		if (!listNumberedDirs(lane.second, kMaxType, types)) return false;
		if (types.empty()) return false;
		++laneCount;
		for (const auto& type : types) {
			std::vector<std::pair<uint32_t, std::filesystem::path>> indexes;
			if (!listNumberedDirs(type.second, 0xFFFFFFFFu, indexes)) return false;
			if (indexes.empty()) return false;
			++typeCount;
			for (const auto& idx : indexes) {
				LeafDir ld;
				ld.lane = lane.first;
				ld.type = type.first;
				ld.index = idx.first;
				ld.path = idx.second;
				leaves.push_back(ld);
			}
		}
	}
	return true;
}

static bool inspectChartDirInternal(const std::filesystem::path& root, ChartInfo& info) {
	info = ChartInfo();
	std::error_code ec;
	if (!std::filesystem::exists(root, ec) || ec || !std::filesystem::is_directory(root, ec) || ec) return false;
	bool haveDict = false;
	std::filesystem::path dictPath;
	std::vector<std::pair<uint32_t, std::filesystem::path>> lanes;
	std::filesystem::directory_iterator it(root, ec);
	if (ec) return false;
	for (const auto& entry : it) {
		std::error_code ec2;
		const bool isDir = entry.is_directory(ec2);
		if (ec2) return false;
		const std::string name = entry.path().filename().string();
		if (!isDir) {
			if (name != "dictionary.bin" || haveDict) return false;
			haveDict = true;
			dictPath = entry.path();
			continue;
		}
		uint32_t laneVal = 0;
		if (!parseCanonicalU32(name, laneVal) || laneVal > kMaxLane) return false;
		lanes.push_back({ laneVal, entry.path() });
	}
	if (!haveDict) return false;
	std::sort(lanes.begin(), lanes.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	std::vector<uint8_t> dictBytes;
	if (!readFileBytes(dictPath, dictBytes)) return false;
	DictInfo d;
	if (!parseDictionary(dictBytes, d)) return false;
	info.totalNotes = d.totalNotes;
	info.logicalBytes = d.logicalBytes;
	info.innerRunMax = d.innerRunMax;
	info.segmentRunMax = d.segmentRunMax;
	info.physicalBytes = (uint64_t)dictBytes.size();
	if (lanes.size() != (size_t)d.laneCount) return false;
	info.laneCount = d.laneCount;
	info.typeCount = 0;
	info.indexCount = 0;
	info.segmentCount = 0;
	U128 totalNotes;
	U128 logicalBytes;
	U128 innerBytes;
	for (const auto& lane : lanes) {
		std::vector<std::pair<uint32_t, std::filesystem::path>> types;
		if (!listNumberedDirs(lane.second, kMaxType, types) || types.empty()) return false;
		for (const auto& type : types) {
			std::vector<std::pair<uint32_t, std::filesystem::path>> indexes;
			if (!listNumberedDirs(type.second, 0xFFFFFFFFu, indexes) || indexes.empty()) return false;
			++info.typeCount;
			for (const auto& idx : indexes) {
				++info.indexCount;
				std::vector<std::filesystem::path> segs;
				if (!listSegmentFiles(idx.second, segs)) return false;
				U128 prevEnd;
				bool havePrev = false;
				for (const auto& sp : segs) {
					std::vector<uint8_t> sb;
					if (!readFileBytes(sp, sb)) return false;
					SegmentInfo si;
					if (!summarizeSegment(sb.data(), sb.size(), si)) return false;
					if (havePrev && u128Cmp(si.startUs, prevEnd) < 0) return false;
					prevEnd = si.endUs;
					havePrev = true;
					U128 sum;
					if (!u128Add(totalNotes, si.noteCount, sum)) return false;
					totalNotes = sum;
					if (!u128Add(logicalBytes, si.logicalBytes, sum)) return false;
					logicalBytes = sum;
					if (!u128Add(innerBytes, si.innerBytes, sum)) return false;
					innerBytes = sum;
					++info.segmentCount;
					if ((uint64_t)sb.size() > (std::numeric_limits<uint64_t>::max)() - info.physicalBytes) return false;
					info.physicalBytes += (uint64_t)sb.size();
				}
			}
		}
	}
	if (info.typeCount != d.typeCount || info.indexCount != d.indexCount) return false;
	if (info.segmentCount != d.segmentCount) return false;
	if (info.physicalBytes != d.physicalBytes) return false;
	if (u128Cmp(totalNotes, d.totalNotes) != 0 || u128Cmp(logicalBytes, d.logicalBytes) != 0) return false;
	return true;
}

bool inspectChartDir(const std::string& root, ChartInfo& info) {
	return inspectChartDirInternal(std::filesystem::path(root), info);
}

bool decodeChartDir(const std::string& root, std::vector<Note>& out, uint64_t maxNotes, ChartInfo* infoOut) {
	out.clear();
	ChartInfo info;
	if (!inspectChartDirInternal(std::filesystem::path(root), info)) return false;
	if (infoOut) *infoOut = info;
	if (info.totalNotes.hi != 0ull || info.totalNotes.lo > maxNotes) return false;
	if (info.totalNotes.lo > (uint64_t)((std::numeric_limits<size_t>::max)() / sizeof(Note))) return false;
	std::vector<LeafDir> leaves;
	uint32_t lc = 0, tc = 0;
	if (!collectLeafDirs(std::filesystem::path(root), leaves, lc, tc)) {
		out.clear();
		return false;
	}
	out.reserve((size_t)info.totalNotes.lo);
	uint64_t remaining = maxNotes;
	for (const LeafDir& leaf : leaves) {
		std::vector<std::filesystem::path> segs;
		if (!listSegmentFiles(leaf.path, segs)) {
			out.clear();
			return false;
		}
		for (const auto& sp : segs) {
			std::vector<uint8_t> sb;
			if (!readFileBytes(sp, sb)) {
				out.clear();
				return false;
			}
			std::vector<Note> part;
			if (!decodeSegment(sb.data(), sb.size(), part, remaining, nullptr)) {
				out.clear();
				return false;
			}
			if ((uint64_t)part.size() > remaining) {
				out.clear();
				return false;
			}
			remaining -= (uint64_t)part.size();
			for (Note n : part) {
				n.idx = leaf.index;
				n.setKind(leaf.type, leaf.lane);
				out.push_back(n);
			}
		}
	}
	if (u128Cmp(u128From((uint64_t)out.size()), info.totalNotes) != 0) {
		out.clear();
		return false;
	}
	return true;
}

static uint16_t zipU16(const uint8_t* p) {
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t zipU32(const uint8_t* p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool validZipName(const std::string& name) {
	if (name.empty() || name[0] == '/') return false;
	for (char c : name) {
		if (c == '\\' || c == ':' || c == '\0') return false;
	}
	size_t start = 0;
	while (start < name.size()) {
		size_t slash = name.find('/', start);
		const bool last = slash == std::string::npos;
		std::string part = last ? name.substr(start) : name.substr(start, slash - start);
		if (!last || !part.empty()) {
			if (part.empty() || part == "." || part == "..") return false;
		}
		if (last) break;
		start = slash + 1;
	}
	return true;
}

bool readZipEntries(const uint8_t* data, size_t size, std::map<std::string, std::vector<uint8_t>>& entries) {
	entries.clear();
	if (!data || size < 22u) return false;
	size_t eocd = (size_t)-1;
	const size_t lo = size > 22u + 65535u ? size - (22u + 65535u) : 0u;
	for (size_t i = size - 22u; ; --i) {
		if (zipU32(data + i) == 0x06054b50u) {
			eocd = i;
			break;
		}
		if (i == lo) break;
	}
	if (eocd == (size_t)-1) return false;
	const uint16_t disk = zipU16(data + eocd + 4);
	const uint16_t cdDisk = zipU16(data + eocd + 6);
	const uint16_t entriesDisk = zipU16(data + eocd + 8);
	const uint16_t entriesTotal = zipU16(data + eocd + 10);
	const uint32_t cdSize = zipU32(data + eocd + 12);
	const uint32_t cdOff = zipU32(data + eocd + 16);
	const uint16_t commentLen = zipU16(data + eocd + 20);
	if (disk != 0u || cdDisk != 0u || entriesDisk != entriesTotal) return false;
	if (eocd + 22u + (size_t)commentLen != size) return false;
	if ((uint64_t)cdOff + (uint64_t)cdSize > (uint64_t)size) return false;
	size_t pos = (size_t)cdOff;
	const size_t cdEnd = pos + (size_t)cdSize;
	for (uint16_t i = 0; i < entriesTotal; ++i) {
		if (pos + 46u > cdEnd) return false;
		if (zipU32(data + pos) != 0x02014b50u) return false;
		const uint16_t flags = zipU16(data + pos + 8);
		const uint16_t method = zipU16(data + pos + 10);
		const uint32_t crc = zipU32(data + pos + 16);
		const uint32_t compSize = zipU32(data + pos + 20);
		const uint32_t uncompSize = zipU32(data + pos + 24);
		const uint16_t nameLen = zipU16(data + pos + 28);
		const uint16_t extraLen = zipU16(data + pos + 30);
		const uint16_t commentLenEntry = zipU16(data + pos + 32);
		const uint16_t diskStart = zipU16(data + pos + 34);
		const uint32_t localOff = zipU32(data + pos + 42);
		if (pos + 46u + (size_t)nameLen + (size_t)extraLen + (size_t)commentLenEntry > cdEnd) return false;
		if ((flags & 1u) != 0u || diskStart != 0u) return false;
		if (method != 0u || compSize != uncompSize) return false;
		const std::string name(reinterpret_cast<const char*>(data + pos + 46u), nameLen);
		pos += 46u + (size_t)nameLen + (size_t)extraLen + (size_t)commentLenEntry;
		if (!validZipName(name)) return false;
		if (!name.empty() && name.back() == '/') continue;
		if (entries.find(name) != entries.end()) return false;
		if ((uint64_t)localOff + 30ull > (uint64_t)size) return false;
		if (zipU32(data + localOff) != 0x04034b50u) return false;
		const uint16_t lflags = zipU16(data + localOff + 6);
		const uint16_t lmethod = zipU16(data + localOff + 8);
		const uint16_t lnameLen = zipU16(data + localOff + 26);
		const uint16_t lextraLen = zipU16(data + localOff + 28);
		if ((lflags & 1u) != 0u || lmethod != 0u) return false;
		const uint64_t dataStart = (uint64_t)localOff + 30ull + (uint64_t)lnameLen + (uint64_t)lextraLen;
		if (dataStart > (uint64_t)size || (uint64_t)compSize > (uint64_t)size - dataStart) return false;
		if ((size_t)lnameLen != (size_t)nameLen) return false;
		if (std::memcmp(data + localOff + 30u, name.data(), nameLen) != 0) return false;
		std::vector<uint8_t> content(compSize);
		if (compSize > 0u) std::memcpy(content.data(), data + (size_t)dataStart, compSize);
		if (crc32(content.data(), content.size()) != crc) return false;
		entries.emplace(name, std::move(content));
	}
	if (pos != cdEnd) return false;
	return true;
}

static bool parseEntryOrdinal(const std::string& stem, uint64_t& out) {
	if (stem.empty() || stem.size() > 20u) return false;
	if (stem.size() > 1u && stem[0] == '0') return false;
	uint64_t v = 0;
	for (char c : stem) {
		if (c < '0' || c > '9') return false;
		const uint64_t digit = (uint64_t)(c - '0');
		if (v > ((std::numeric_limits<uint64_t>::max)() - digit) / 10ull) return false;
		v = v * 10ull + digit;
	}
	if (std::to_string(v) != stem) return false;
	out = v;
	return true;
}

static bool parseSegEntryKey(const std::string& key, LeafKey& out, uint64_t& ord) {
	size_t s1 = key.find('/');
	if (s1 == std::string::npos) return false;
	size_t s2 = key.find('/', s1 + 1);
	if (s2 == std::string::npos) return false;
	size_t s3 = key.find('/', s2 + 1);
	if (s3 == std::string::npos) return false;
	if (key.find('/', s3 + 1) != std::string::npos) return false;
	if (!parseCanonicalU32(key.substr(0, s1), out.lane) || out.lane > kMaxLane) return false;
	if (!parseCanonicalU32(key.substr(s1 + 1, s2 - s1 - 1), out.type) || out.type > kMaxType) return false;
	if (!parseCanonicalU32(key.substr(s2 + 1, s3 - s2 - 1), out.index)) return false;
	const std::string file = key.substr(s3 + 1);
	if (file.size() <= 4u) return false;
	if (file.compare(file.size() - 4u, 4u, ".seg") != 0) return false;
	return parseEntryOrdinal(file.substr(0, file.size() - 4u), ord);
}

static bool inspectEntriesInternal(const std::map<std::string, std::vector<uint8_t>>& entries, ChartInfo& info, std::map<LeafKey, std::vector<const std::vector<uint8_t>*>>* leavesOut) {
	info = ChartInfo();
	auto dictIt = entries.find("dictionary.bin");
	if (dictIt == entries.end()) return false;
	DictInfo d;
	if (!parseDictionary(dictIt->second, d)) return false;
	auto dictBytes = (uint64_t)dictIt->second.size();
	std::map<LeafKey, std::vector<std::pair<uint64_t, const std::vector<uint8_t>*>>> found;
	for (const auto& kv : entries) {
		if (kv.first == "dictionary.bin") continue;
		if (kv.first.find('/') == std::string::npos) return false;
		LeafKey key;
		uint64_t ord = 0;
		if (!parseSegEntryKey(kv.first, key, ord)) return false;
		found[key].push_back({ ord, &kv.second });
	}
	std::set<uint32_t> lanes;
	std::set<std::pair<uint32_t, uint32_t>> types;
	U128 totalNotes;
	U128 logicalBytes;
	U128 innerBytes;
	uint64_t physical = dictBytes;
	uint64_t segmentCount = 0;
	if (leavesOut) leavesOut->clear();
	for (auto& kv : found) {
		auto& segs = kv.second;
		std::sort(segs.begin(), segs.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		U128 prevEnd;
		bool havePrev = false;
		for (size_t i = 0; i < segs.size(); ++i) {
			if (segs[i].first != (uint64_t)i) return false;
			const std::vector<uint8_t>* sb = segs[i].second;
			if (!sb) return false;
			SegmentInfo si;
			if (!summarizeSegment(sb->data(), sb->size(), si)) return false;
			if (havePrev && u128Cmp(si.startUs, prevEnd) < 0) return false;
			prevEnd = si.endUs;
			havePrev = true;
			U128 sum;
			if (!u128Add(totalNotes, si.noteCount, sum)) return false;
			totalNotes = sum;
			if (!u128Add(logicalBytes, si.logicalBytes, sum)) return false;
			logicalBytes = sum;
			if (!u128Add(innerBytes, si.innerBytes, sum)) return false;
			innerBytes = sum;
			if ((uint64_t)sb->size() > (std::numeric_limits<uint64_t>::max)() - physical) return false;
			physical += (uint64_t)sb->size();
			++segmentCount;
			if (leavesOut) (*leavesOut)[kv.first].push_back(sb);
		}
		lanes.insert(kv.first.lane);
		types.insert({ kv.first.lane, kv.first.type });
	}
	if (lanes.size() != (size_t)d.laneCount) return false;
	if (types.size() != (size_t)d.typeCount) return false;
	if (found.size() != (size_t)d.indexCount) return false;
	if (segmentCount != d.segmentCount) return false;
	if (physical != d.physicalBytes) return false;
	if (u128Cmp(totalNotes, d.totalNotes) != 0 || u128Cmp(logicalBytes, d.logicalBytes) != 0) return false;
	info.totalNotes = d.totalNotes;
	info.logicalBytes = d.logicalBytes;
	info.segmentCount = segmentCount;
	info.physicalBytes = physical;
	info.laneCount = d.laneCount;
	info.typeCount = d.typeCount;
	info.indexCount = d.indexCount;
	info.innerRunMax = d.innerRunMax;
	info.segmentRunMax = d.segmentRunMax;
	return true;
}

bool inspectChartFile(const std::string& path, ChartInfo& info) {
	std::vector<uint8_t> bytes;
	if (!readFileBytes(std::filesystem::path(path), bytes)) return false;
	std::map<std::string, std::vector<uint8_t>> entries;
	if (!readZipEntries(bytes.data(), bytes.size(), entries)) return false;
	return inspectEntriesInternal(entries, info, nullptr);
}

bool decodeChartFile(const std::string& path, std::vector<Note>& out, uint64_t maxNotes, ChartInfo* infoOut) {
	out.clear();
	std::vector<uint8_t> bytes;
	if (!readFileBytes(std::filesystem::path(path), bytes)) return false;
	std::map<std::string, std::vector<uint8_t>> entries;
	if (!readZipEntries(bytes.data(), bytes.size(), entries)) return false;
	ChartInfo info;
	std::map<LeafKey, std::vector<const std::vector<uint8_t>*>> leaves;
	if (!inspectEntriesInternal(entries, info, &leaves)) return false;
	if (infoOut) *infoOut = info;
	if (info.totalNotes.hi != 0ull || info.totalNotes.lo > maxNotes) return false;
	if (info.totalNotes.lo > (uint64_t)((std::numeric_limits<size_t>::max)() / sizeof(Note))) return false;
	out.reserve((size_t)info.totalNotes.lo);
	uint64_t remaining = maxNotes;
	for (const auto& kv : leaves) {
		for (const std::vector<uint8_t>* sb : kv.second) {
			std::vector<Note> part;
			if (!decodeSegment(sb->data(), sb->size(), part, remaining, nullptr)) {
				out.clear();
				return false;
			}
			if ((uint64_t)part.size() > remaining) {
				out.clear();
				return false;
			}
			remaining -= (uint64_t)part.size();
			for (Note n : part) {
				n.idx = kv.first.index;
				n.setKind(kv.first.type, kv.first.lane);
				out.push_back(n);
			}
		}
	}
	if (u128Cmp(u128From((uint64_t)out.size()), info.totalNotes) != 0) {
		out.clear();
		return false;
	}
	return true;
}

bool decodeChartFileCounted(const std::string& path, std::vector<Note>& out, std::vector<uint64_t>& extras,
		uint64_t compactThreshold, uint64_t maxMaterialize, ChartInfo* infoOut) {
	out.clear();
	extras.clear();
	std::vector<uint8_t> bytes;
	if (!readFileBytes(std::filesystem::path(path), bytes)) return false;
	std::map<std::string, std::vector<uint8_t>> entries;
	if (!readZipEntries(bytes.data(), bytes.size(), entries)) return false;
	ChartInfo info;
	std::map<LeafKey, std::vector<const std::vector<uint8_t>*>> leaves;
	if (!inspectEntriesInternal(entries, info, &leaves)) return false;
	if (infoOut) *infoOut = info;
	U128 total;
	uint64_t materialized = 0;
	bool haveLast = false;
	LeafKey lastKey;
	double lastPos = 0.0;
	double lastDur = 0.0;
	for (const auto& kv : leaves) {
		for (const std::vector<uint8_t>* sb : kv.second) {
			const LeafKey key = kv.first;
			bool ok = streamSegmentRuns(sb->data(), sb->size(), [&](const StreamRun& sr) -> bool {
				if (sr.notes.hi == 0ull && sr.notes.lo == 0ull) return true;
				U128 sum;
				if (!u128Add(total, sr.notes, sum)) return false;
				total = sum;
				const double dur = (double)sr.durUs / 1000.0;
				if (sr.deltaUs < tfvc::kCompactStackMaxDeltaUs
						&& u128Cmp(sr.notes, u128From(compactThreshold)) >= 0) {
					if (sr.notes.hi != 0ull) return false;
					if (out.size() >= (size_t)((std::numeric_limits<size_t>::max)() / sizeof(Note))) return false;
					const double p = u128ToSeconds(sr.firstPosUs);
					if (haveLast && lastKey.index == key.index && lastKey.type == key.type
							&& lastKey.lane == key.lane && lastPos == p && lastDur == dur) {
						U128 merged;
						if (u128Add(u128From(extras.back()), sr.notes, merged) && merged.hi == 0ull) {
							extras.back() = merged.lo;
							return true;
						}
					}
					Note n;
					n.pos = p;
					n.dur = dur;
					n.idx = key.index;
					n.setKind(key.type, key.lane);
					out.push_back(n);
					extras.push_back(sr.notes.lo - 1ull);
					haveLast = true;
					lastKey = key;
					lastPos = p;
					lastDur = dur;
					return true;
				}
				haveLast = false;
				if (sr.notes.hi != 0ull || sr.notes.lo > maxMaterialize - materialized) return false;
				const uint64_t nCount = sr.notes.lo;
				if (nCount > (uint64_t)((std::numeric_limits<size_t>::max)() - out.size())) return false;
				U128 pos = sr.firstPosUs;
				double lastEmittedPos = 0.0;
				for (uint64_t i = 0; i < nCount; ++i) {
					Note n;
					n.pos = u128ToSeconds(pos);
					n.dur = dur;
					n.idx = key.index;
					n.setKind(key.type, key.lane);
					out.push_back(n);
					extras.push_back(0ull);
					lastEmittedPos = n.pos;
					U128 next;
					if (i + 1ull < nCount) {
						if (!u128Add(pos, u128From(sr.deltaUs), next)) return false;
						pos = next;
					}
				}
				materialized += nCount;
				if (nCount > 0ull) {
					haveLast = true;
					lastKey = key;
					lastPos = lastEmittedPos;
					lastDur = dur;
				}
				return true;
			}, nullptr);
			if (!ok) {
				out.clear();
				extras.clear();
				return false;
			}
		}
	}
	if (u128Cmp(total, info.totalNotes) != 0 || out.size() != extras.size()) {
		out.clear();
		extras.clear();
		return false;
	}
	return true;
}

}
