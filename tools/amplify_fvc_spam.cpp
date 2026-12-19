// Amplify every note of an FVC6 chart by repeating it at finer positions
// inside the interval from its source position to the next source position.
//
// Local granular mode:
//   - Notes at the same source position form one chord group.
//   - Every group is repeated M times (default 768) across [p_i, p_{i+1})
//     on the FVC6 1e-13 s tick grid. Copy j uses tick:
//         p_i_tick + floor(j * (p_{i+1}_tick - p_i_tick) / M)
//   - Note fields (duration, index, type, lane) stay unchanged.
//   - The last group uses the previous group's tick gap to place its copies.
//   - The song start and original source positions stay fixed; positions
//     become M times finer locally instead of compressing and repeating the
//     whole song. The last group's copies fill one previous-gap tail after
//     the last source position (about 0.11 ms for the default chart).
//
// v11 hybrid output:
//   - The file is encoded in place: header, seek table, global duration
//     block and every hybrid shard record are written straight to the output
//     file at their final offsets. Only one 0.125 s cell of split notes and
//     one shard record buffer exist in memory.
//   - Shards are 0.125 s always. Each shard has part 1 (sustained notes and
//     notes with a gap over 32 ms, flat SOA command slots) and part 2 (dense
//     tap notes, plane record). Any duration sends the whole equal-position
//     chord to part 1.
//
// Decode-memory note:
//   Hybrid shards decode through the chunked streaming path. The chunked
//   reader merges the normal SOA stream and the dense plane record into
//   rolling chunk buffers, so a full decode does not need a whole shard or a
//   whole chart in RAM. decodeFileStreamSoaInPlace writes STREAM blocks
//   directly into caller-owned flat SOA slots.
//
// Only FVC6 input is supported. Input with more than 20M notes is rejected
// before decode so a huge existing monster cannot request a multi-GB source.
//
// Usage:
//   amplify_fvc_spam [input.fvc] [output.fvc] [multiplier] [--verify]
// Defaults:
//   input  = bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc
//   output = bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-spam-768.fvc
//   multiplier = 768

#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#ifdef _WIN32
#include <psapi.h>
#include <windows.h>
#endif

namespace {

using fvc6::Note;

struct Group {
	int64_t tick = 0;
	uint64_t start = 0;
	uint64_t count = 0;
};

struct PeakMem {
	uint64_t peakWorking = 0;
};

static PeakMem readPeakMem() {
	PeakMem m;
#ifdef _WIN32
	PROCESS_MEMORY_COUNTERS_EX pmc{};
	if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) {
		m.peakWorking = (uint64_t)pmc.PeakWorkingSetSize;
	}
#endif
	return m;
}

static bool sameFilePath(const std::string& a, const std::string& b) {
	if (a == b) return true;
	std::error_code ec;
	if (std::filesystem::exists(b, ec) && !ec) {
		const bool eq = std::filesystem::equivalent(a, b, ec);
		if (!ec && eq) return true;
	}
	ec.clear();
	const std::filesystem::path pa = std::filesystem::absolute(a, ec).lexically_normal();
	if (ec) return false;
	ec.clear();
	const std::filesystem::path pb = std::filesystem::absolute(b, ec).lexically_normal();
	if (ec) return false;
	return pa == pb;
}

static double mb(uint64_t bytes) { return (double)bytes / (1024.0 * 1024.0); }

static bool readAll(const std::string& path, std::vector<uint8_t>& out) {
	std::ifstream in(path, std::ios::binary);
	if (!in) return false;
	out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	return !in.bad();
}

static bool writeAll(std::ofstream& out, const uint8_t* p, size_t n) {
	if (n == 0) return true;
	out.write(reinterpret_cast<const char*>(p), (std::streamsize)n);
	return out.good();
}

struct PartialFileGuard {
	std::string path;
	bool keep = false;
	~PartialFileGuard() {
		if (!keep && !path.empty()) std::remove(path.c_str());
	}
};

static void buildGlobalBlock(const std::vector<uint64_t>& globalDur, std::vector<uint8_t>& block) {
	block.clear();
	block.insert(block.end(), { 'F', 'G', 'D', '1' });
	fvc6::putVar(block, (uint64_t)globalDur.size());
	for (uint64_t b : globalDur) {
		for (int i = 0; i < 8; ++i) block.push_back((uint8_t)(b >> (8 * i)));
	}
	const uint16_t crc = fvc6::crc16ccitt(block.data(), block.size());
	block.push_back((uint8_t)(crc & 0xFFu));
	block.push_back((uint8_t)(crc >> 8));
}

static bool computeBodyHash(const std::string& path, uint64_t fileBytes, uint64_t& hashOut) {
	std::ifstream in(path, std::ios::binary);
	if (!in) return false;
	in.seekg((std::streamoff)sizeof(fvc6::FileHeader), std::ios::beg);
	if (!in) return false;
	uint64_t hash = 0xcbf29ce484222325ull;
	uint64_t remain = fileBytes - sizeof(fvc6::FileHeader);
	std::vector<uint8_t> buf(1u << 20);
	while (remain > 0) {
		const size_t want = (size_t)std::min<uint64_t>(remain, buf.size());
		in.read(reinterpret_cast<char*>(buf.data()), (std::streamsize)want);
		if ((size_t)in.gcount() != want) return false;
		hash = fvc6::fnv1a(buf.data(), want, hash);
		remain -= want;
	}
	hashOut = hash;
	return true;
}

static bool patchSeekTable(const std::string& path, uint32_t seekCount,
						   const std::vector<uint64_t>& seekOffsets) {
	std::fstream out(path, std::ios::binary | std::ios::in | std::ios::out);
	if (!out) return false;
	out.seekp((std::streamoff)sizeof(fvc6::FileHeader), std::ios::beg);
	for (uint32_t b = 0; b < seekCount; ++b) {
		const uint64_t v = seekOffsets[(size_t)b];
		uint8_t le[8];
		for (int i = 0; i < 8; ++i) le[i] = (uint8_t)((v >> (8 * i)) & 0xFFu);
		out.write(reinterpret_cast<const char*>(le), 8);
		if (!out.good()) return false;
	}
	out.flush();
	return out.good();
}

static bool patchHeader(const std::string& path, const fvc6::FileHeader& fh) {
	std::fstream out(path, std::ios::binary | std::ios::in | std::ios::out);
	if (!out) return false;
	out.seekp(0, std::ios::beg);
	out.write(reinterpret_cast<const char*>(&fh), (std::streamsize)sizeof(fh));
	out.flush();
	return out.good();
}

class GranularPlan {
public:
	GranularPlan(const std::vector<Group>& groups, uint64_t multiplier)
		: groups_(groups), multiplier_(multiplier) {}

	// Tick interval used to place copies of group gi. The last group repeats
	// the previous unique-position gap so its copies are still distinct.
	int64_t spanTicks(size_t gi) const {
		if (gi + 1 < groups_.size()) return groups_[gi + 1].tick - groups_[gi].tick;
		if (gi > 0) return groups_[gi].tick - groups_[gi - 1].tick;
		return 0;
	}

	int64_t subTick(size_t gi, uint64_t j) const {
		const int64_t base = groups_[gi].tick;
		const int64_t span = spanTicks(gi);
		if (span <= 0 || j == 0) return base;
		// main() checks that j * span stays inside uint64_t.
		const uint64_t off = (j * (uint64_t)span) / multiplier_;
		return base + (int64_t)off;
	}

private:
	const std::vector<Group>& groups_;
	uint64_t multiplier_;
};

} // namespace

int main(int argc, char** argv) {
	std::string inputPath = "bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc";
	std::string outputPath = "bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-spam-768.fvc";
	uint64_t multiplier = 768;
	bool verify = false;
	int positional = 0;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg == "--verify") {
			verify = true;
		} else if (arg == "--help" || arg == "-h") {
			std::printf("Usage: %s [input.fvc] [output.fvc] [multiplier] [--verify]\n", argv[0]);
			return 0;
		} else if (positional == 0) {
			inputPath = arg;
			++positional;
		} else if (positional == 1) {
			outputPath = arg;
			++positional;
		} else if (positional == 2) {
			char* end = nullptr;
			const unsigned long long v = std::strtoull(arg.c_str(), &end, 10);
			if (!end || *end != '\0' || v == 0) {
				std::fprintf(stderr, "Invalid multiplier: %s\n", arg.c_str());
				return 2;
			}
			multiplier = (uint64_t)v;
			++positional;
		} else {
			std::fprintf(stderr, "Unexpected argument: %s\n", arg.c_str());
			return 2;
		}
	}

	if (sameFilePath(inputPath, outputPath)) {
		std::fprintf(stderr, "Output path must differ from input path: %s\n", inputPath.c_str());
		return 2;
	}
	const auto t0 = std::chrono::steady_clock::now();
	std::vector<uint8_t> inputBytes;
	if (!readAll(inputPath, inputBytes)) {
		std::fprintf(stderr, "Cannot read input: %s\n", inputPath.c_str());
		return 1;
	}
	fvc6::ParsedFile inputParsed;
	if (!fvc6::parseFile(inputBytes.data(), inputBytes.size(), inputParsed)) {
		std::fprintf(stderr, "Input is not a valid FVC6 chart: %s\n", inputPath.c_str());
		return 1;
	}
	const uint64_t kMaxSourceNotes = 20ull * 1024ull * 1024ull;
	if (inputParsed.hdr.noteCount > kMaxSourceNotes) {
		std::fprintf(stderr, "Input has %llu notes; this script accepts at most %llu source notes.\n",
			(unsigned long long)inputParsed.hdr.noteCount,
			(unsigned long long)kMaxSourceNotes);
		return 1;
	}
	std::vector<Note> source;
	if (!fvc6::decodeFile(inputBytes.data(), inputBytes.size(), source) || source.empty()
			|| (uint64_t)source.size() != inputParsed.hdr.noteCount) {
		std::fprintf(stderr, "Cannot decode input chart: %s\n", inputPath.c_str());
		return 1;
	}
	std::printf("input: %s (%zu bytes, %zu notes, %.17g .. %.17g s)\n",
		inputPath.c_str(), inputBytes.size(), source.size(), source.front().pos, source.back().pos);

	// Group notes that share one source position (one chord/tick).
	std::vector<Group> groups;
	groups.reserve(source.size());
	int64_t firstTick = 0;
	int64_t prevTick = 0;
	for (size_t i = 0; i < source.size(); ++i) {
		int64_t tick = 0;
		if (!fvc6::tickOfPos(source[i].pos, tick)) {
			std::fprintf(stderr, "Source note %zu is not on the 1e-13 s tick grid.\n", i);
			return 1;
		}
		if (i == 0) {
			firstTick = tick;
		} else if (tick < prevTick) {
			std::fprintf(stderr, "Source notes are not sorted at note %zu.\n", i);
			return 1;
		}
		if (!groups.empty() && groups.back().tick == tick) {
			++groups.back().count;
		} else {
			Group g;
			g.tick = tick;
			g.start = (uint64_t)i;
			g.count = 1;
			groups.push_back(g);
		}
		prevTick = tick;
	}
	if (groups.empty()) {
		std::fprintf(stderr, "No note groups.\n");
		return 1;
	}
	if (multiplier > fvc6::kMaxNoteCount / (uint64_t)source.size()) {
		std::fprintf(stderr, "Multiplier overflows the FVC6 note count.\n");
		return 1;
	}
	const uint64_t totalNotes = (uint64_t)source.size() * multiplier;
	if (totalNotes < 2) {
		std::fprintf(stderr, "Need at least two output notes.\n");
		return 1;
	}
	if (totalNotes > (uint64_t)std::numeric_limits<int64_t>::max()) {
		std::fprintf(stderr, "Too many output notes.\n");
		return 1;
	}
	GranularPlan plan(groups, multiplier);
	uint64_t maxSpan = 0;
	for (size_t gi = 0; gi < groups.size(); ++gi) {
		const int64_t span = plan.spanTicks(gi);
		if (span > 0 && (uint64_t)span > maxSpan) maxSpan = (uint64_t)span;
	}
	if (multiplier > 1 && maxSpan > std::numeric_limits<uint64_t>::max() / (multiplier - 1)) {
		std::fprintf(stderr, "Tick spacing multiplication would overflow.\n");
		return 1;
	}
	if (maxSpan > (uint64_t)std::numeric_limits<int64_t>::max()
			|| groups.back().tick > std::numeric_limits<int64_t>::max() - (int64_t)maxSpan) {
		std::fprintf(stderr, "Output tick position would overflow.\n");
		return 1;
	}
	if (groups.size() == 1 && multiplier > 1) {
		std::printf("warning: only one unique source position; all copies share one tick\n");
	}

	int64_t finalTick = plan.subTick(groups.size() - 1, multiplier - 1);
	int64_t baseSecond = 0, lastSecond = 0;
	if (!fvc6::secondOfPos(fvc6::posOfTick(firstTick), baseSecond)
			|| !fvc6::secondOfPos(fvc6::posOfTick(finalTick), lastSecond)
			|| lastSecond < baseSecond) {
		std::fprintf(stderr, "Invalid shard second range.\n");
		return 1;
	}
	if (lastSecond - baseSecond + 1 > (int64_t)0xFFFFFFFFll) {
		std::fprintf(stderr, "Seek table is too large.\n");
		return 1;
	}
	const uint64_t seekCount64 = (uint64_t)(lastSecond - baseSecond) + 1;
	if (seekCount64 > (fvc6::kMaxNoteCount - sizeof(fvc6::FileHeader)) / 8ull
			|| seekCount64 > (uint64_t)(SIZE_MAX / sizeof(uint64_t))) {
		std::fprintf(stderr, "Seek table is too large.\n");
		return 1;
	}
	const uint32_t seekCount = (uint32_t)seekCount64;
	const uint64_t seekTableBytes = seekCount64 * 8ull;
	const uint64_t dataOffset = sizeof(fvc6::FileHeader) + seekTableBytes;
	if (dataOffset > fvc6::kMaxNoteCount) {
		std::fprintf(stderr, "Data offset is too large.\n");
		return 1;
	}

	std::printf("groups: %zu unique source positions, %zu notes\n", groups.size(), source.size());
	std::printf("amplify: %llu x %zu = %llu notes (local granular repeat)\n",
		(unsigned long long)multiplier, source.size(), (unsigned long long)totalNotes);
	std::printf("shards: 0.125 s hybrid cells, seconds %lld..%lld\n",
		(long long)baseSecond, (long long)lastSecond);
	std::printf("time range: %.17g .. %.17g s\n",
		fvc6::posOfTick(firstTick), fvc6::posOfTick(finalTick));
	std::fflush(stdout);

	std::vector<uint64_t> globalDur;
	for (const Note& n : source) {
		if (n.dur > 0.0) globalDur.push_back(fvc6::bitsOf(n.dur));
	}
	std::sort(globalDur.begin(), globalDur.end());
	globalDur.erase(std::unique(globalDur.begin(), globalDur.end()), globalDur.end());
	std::vector<uint8_t> globalBlock;
	buildGlobalBlock(globalDur, globalBlock);
	const uint64_t shardStartOffset = dataOffset + (uint64_t)globalBlock.size();
	if (shardStartOffset > fvc6::kMaxNoteCount) {
		std::fprintf(stderr, "Global duration block is too large.\n");
		return 1;
	}

	const std::string partialPath = outputPath + ".partial";
	PartialFileGuard partialGuard{ partialPath };
	std::remove(partialPath.c_str());
	std::ofstream outFile(partialPath, std::ios::binary | std::ios::trunc);
	if (!outFile) {
		std::fprintf(stderr, "Cannot open output: %s\n", partialPath.c_str());
		return 1;
	}
	std::vector<uint8_t> zeroHeader(sizeof(fvc6::FileHeader), 0);
	if (!writeAll(outFile, zeroHeader.data(), zeroHeader.size())) {
		std::fprintf(stderr, "Cannot write header placeholder.\n");
		return 1;
	}
	std::vector<uint8_t> seekZeros((size_t)seekTableBytes, 0);
	if (!writeAll(outFile, seekZeros.data(), seekZeros.size())) {
		std::fprintf(stderr, "Cannot write seek table placeholder.\n");
		return 1;
	}
	if (!writeAll(outFile, globalBlock.data(), globalBlock.size())) {
		std::fprintf(stderr, "Cannot write global duration block.\n");
		return 1;
	}

	const double unit = (double)fvc6::kHybridShardUnits * fvc6::kShardUnitSeconds;
	const uint64_t* gdur = globalDur.empty() ? nullptr : globalDur.data();
	std::vector<uint64_t> seekOffsets((size_t)seekCount, 0);
	uint64_t cursor = shardStartOffset;
	uint64_t written = 0;
	uint64_t totalShards = 0;
	std::vector<uint8_t> blob;
	fvc6::FileShardMeta meta;
	std::vector<Note> normalPart, densePart, curGroupNotes;
	double curBase = 0.0;
	bool haveCell = false;
	bool havePrevGroup = false, havePending = false;
	double prevGroupPos = 0.0, pendingPos = 0.0;
	int64_t lastLoggedSecond = std::numeric_limits<int64_t>::min();

	auto flushCell = [&]() -> bool {
		if (!haveCell) return true;
		if (normalPart.empty() && densePart.empty()) {
			std::fprintf(stderr, "Empty hybrid cell at %.17g.\n", curBase);
			return false;
		}
		if (!fvc6::encodeHybridShard(
				normalPart.empty() ? nullptr : normalPart.data(), normalPart.size(),
				densePart.empty() ? nullptr : densePart.data(), densePart.size(),
				curBase, gdur, globalDur.size(), blob, meta)) {
			std::fprintf(stderr, "encodeHybridShard failed at %.17g.\n", curBase);
			return false;
		}
		if (blob.empty() || (uint64_t)blob.size() > fvc6::kMaxNoteCount
				|| cursor > fvc6::kMaxNoteCount
				|| (uint64_t)blob.size() > fvc6::kMaxNoteCount - cursor) {
			std::fprintf(stderr, "Shard at %.17g makes the file too large.\n", curBase);
			return false;
		}
		const double endPos = curBase + unit;
		int64_t sec = 0;
		if (!fvc6::secondOfPos(curBase, sec)) {
			std::fprintf(stderr, "Invalid second for shard %.17g.\n", curBase);
			return false;
		}
		int guard = 0;
		for (; guard < 16 && (double)sec < endPos; ++sec, ++guard) {
			if (sec < baseSecond) continue;
			if (sec > lastSecond) break;
			const uint64_t bucket = (uint64_t)(sec - baseSecond);
			if (bucket >= seekCount) return false;
			if (seekOffsets[(size_t)bucket] == 0) seekOffsets[(size_t)bucket] = cursor;
		}
		if (!writeAll(outFile, blob.data(), blob.size())) {
			std::fprintf(stderr, "Write failed at %.17g.\n", curBase);
			return false;
		}
		cursor += blob.size();
		++totalShards;
		normalPart.clear();
		densePart.clear();
		haveCell = false;
		int64_t logSec = 0;
		if (fvc6::secondOfPos(curBase, logSec) && logSec != lastLoggedSecond) {
			lastLoggedSecond = logSec;
			const PeakMem pm = readPeakMem();
			const double elapsed = std::chrono::duration<double>(
				std::chrono::steady_clock::now() - t0).count();
			std::printf("  sec %lld: %llu shards, %llu / %llu notes, file %llu B, peak %.1f MiB, %.1fs\n",
				(long long)logSec, (unsigned long long)totalShards,
				(unsigned long long)written, (unsigned long long)totalNotes,
				(unsigned long long)cursor, mb(pm.peakWorking), elapsed);
			std::fflush(stdout);
		}
		return true;
	};

	auto finalizeGroup = [&](bool hasNext, double nextPos) -> bool {
		if (!havePending) return true;
		const bool normal = fvc6::hybridGroupIsNormal(curGroupNotes.data(), curGroupNotes.size(),
			hasNext, nextPos, havePrevGroup, prevGroupPos);
		const double base = std::floor(pendingPos / unit) * unit;
		if (haveCell && base != curBase) {
			if (!flushCell()) return false;
		}
		if (!haveCell) {
			curBase = base;
			haveCell = true;
		}
		std::vector<Note>& dst = normal ? normalPart : densePart;
		dst.insert(dst.end(), curGroupNotes.begin(), curGroupNotes.end());
		prevGroupPos = pendingPos;
		havePrevGroup = true;
		havePending = false;
		curGroupNotes.clear();
		return true;
	};

	int64_t prevOutTick = std::numeric_limits<int64_t>::min();
	bool genOk = true;
	for (size_t gi = 0; gi < groups.size() && genOk; ++gi) {
		const Group& g = groups[gi];
		for (uint64_t j = 0; j < multiplier && genOk; ++j) {
			const int64_t tick = plan.subTick(gi, j);
			if (tick < prevOutTick) {
				std::fprintf(stderr, "Generated ticks are not sorted.\n");
				genOk = false;
				break;
			}
			prevOutTick = tick;
			const double pos = fvc6::posOfTick(tick);
			if (havePending && pos != pendingPos) {
				if (!finalizeGroup(true, pos)) { genOk = false; break; }
			}
			if (!havePending) {
				pendingPos = pos;
				havePending = true;
				curGroupNotes.clear();
			}
			try {
				for (uint64_t k = 0; k < g.count; ++k) {
					Note out = source[(size_t)(g.start + k)];
					out.pos = pos;
					curGroupNotes.push_back(out);
				}
			} catch (...) {
				std::fprintf(stderr, "Out of memory while building one note group.\n");
				genOk = false;
				break;
			}
			written += g.count;
			if (written > totalNotes) {
				std::fprintf(stderr, "Note count overflow during generation.\n");
				genOk = false;
				break;
			}
		}
	}
	if (genOk) {
		if (!finalizeGroup(false, 0.0)) genOk = false;
		if (genOk && !flushCell()) genOk = false;
	}
	if (!genOk) return 1;
	if (written != totalNotes || totalShards == 0 || havePending || haveCell
			|| !normalPart.empty() || !densePart.empty()) {
		std::fprintf(stderr, "Final note count mismatch: wrote %llu / %llu, shards %llu.\n",
			(unsigned long long)written, (unsigned long long)totalNotes,
			(unsigned long long)totalShards);
		return 1;
	}
	if (totalShards > 0xFFFFFFFFull) {
		std::fprintf(stderr, "Too many shards.\n");
		return 1;
	}
	outFile.flush();
	if (!outFile.good()) {
		std::fprintf(stderr, "Final flush failed.\n");
		return 1;
	}
	outFile.close();
	if (!patchSeekTable(partialPath, seekCount, seekOffsets)) {
		std::fprintf(stderr, "Cannot patch seek table.\n");
		return 1;
	}
	uint64_t bodyHash = 0;
	if (!computeBodyHash(partialPath, cursor, bodyHash)) {
		std::fprintf(stderr, "Cannot hash output body.\n");
		return 1;
	}
	fvc6::FileHeader fh{};
	std::memcpy(fh.magic, "FVC6", 4);
	fh.ver = fvc6::kFileVersion;
	fh.headerBytes = sizeof(fvc6::FileHeader);
	fh.shardCount = (uint32_t)totalShards;
	fh.flags = 0;
	fh.noteCount = totalNotes;
	fh.dirOffset = sizeof(fvc6::FileHeader);
	fh.dataOffset = dataOffset;
	fh.fileBytes = cursor;
	fh.bodyHash = bodyHash;
	std::memcpy(&fh.reserved, &baseSecond, 8);
	if (!patchHeader(partialPath, fh)) {
		std::fprintf(stderr, "Cannot patch header.\n");
		return 1;
	}

	fvc6::MappedFile mapped;
	if (!mapped.open(partialPath)) {
		std::fprintf(stderr, "Cannot reopen output for validation.\n");
		return 1;
	}
	fvc6::ParsedFile pf;
	if (!fvc6::parseFile(mapped.data(), mapped.size(), pf)) {
		std::fprintf(stderr, "Generated file failed parseFile validation.\n");
		return 1;
	}
	if (pf.hdr.noteCount != totalNotes || (uint64_t)pf.hdr.shardCount != totalShards) {
		std::fprintf(stderr, "Generated file header mismatch.\n");
		return 1;
	}

	// Release the largest write buffers before verification allocates decoded notes.
	std::vector<Note>().swap(normalPart);
	std::vector<Note>().swap(densePart);
	std::vector<Note>().swap(curGroupNotes);
	std::vector<uint8_t>().swap(blob);

	if (verify) {
		std::printf("verifying every shard and note...\n");
		std::fflush(stdout);
		std::vector<Note> decoded;
		size_t vgi = 0;
		uint64_t vj = 0;
		uint64_t vk = 0;
		uint64_t checked = 0;
		double cachedPos = 0.0;
		for (uint32_t s = 0; s < pf.hdr.shardCount; ++s) {
			const fvc6::DirEntry& e = pf.dir[s];
			if (!fvc6::decodeFileShard(mapped.data() + pf.offsets[s],
					(size_t)e.compressedBytes, e, decoded)) {
				std::fprintf(stderr, "Verify decode failed at shard %u.\n", s);
				return 1;
			}
			if ((uint64_t)decoded.size() != e.noteCount) {
				std::fprintf(stderr, "Verify count mismatch at shard %u.\n", s);
				return 1;
			}
			for (const Note& got : decoded) {
				if (vgi >= groups.size()) {
					std::fprintf(stderr, "Verify ran past source groups.\n");
					return 1;
				}
				const Group& g = groups[vgi];
				if (vk == 0)
					cachedPos = fvc6::posOfTick(plan.subTick(vgi, vj));
				const Note& src = source[(size_t)(g.start + vk)];
				if (fvc6::bitsOf(got.pos) != fvc6::bitsOf(cachedPos)
						|| fvc6::bitsOf(got.dur) != fvc6::bitsOf(src.dur)
						|| got.idx != src.idx || got.kindLo != src.kindLo) {
					std::fprintf(stderr, "Verify mismatch at shard %u note %llu (group %zu j %llu k %llu).\n",
						s, (unsigned long long)checked, vgi,
						(unsigned long long)vj, (unsigned long long)vk);
					return 1;
				}
				++checked;
				if (++vk == g.count) {
					vk = 0;
					if (++vj == multiplier) {
						vj = 0;
						++vgi;
					}
				}
			}
		}
		if (vgi != groups.size() || vj != 0 || vk != 0 || checked != totalNotes) {
			std::fprintf(stderr, "Verify ended early or late: %llu / %llu.\n",
				(unsigned long long)checked, (unsigned long long)totalNotes);
			return 1;
		}
		const PeakMem pm = readPeakMem();
		std::printf("all %llu notes verified in %u shards (peak %.1f MiB, %.1fs)\n",
			(unsigned long long)totalNotes, pf.hdr.shardCount, mb(pm.peakWorking),
			std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
	}
	mapped.close();
#ifdef _WIN32
	if (!MoveFileExA(partialPath.c_str(), outputPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
		std::fprintf(stderr, "Cannot move output into place: %s\n", outputPath.c_str());
		return 1;
	}
#else
	if (std::rename(partialPath.c_str(), outputPath.c_str()) != 0) {
		std::fprintf(stderr, "Cannot move output into place: %s\n", outputPath.c_str());
		return 1;
	}
#endif
	partialGuard.keep = true;
	const PeakMem pm = readPeakMem();
	const double totalSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	std::printf("wrote %s: %llu bytes, %llu notes, %u shards, peak %.1f MiB, %.1fs\n",
		outputPath.c_str(), (unsigned long long)cursor, (unsigned long long)totalNotes,
		pf.hdr.shardCount, mb(pm.peakWorking), totalSec);
	return 0;
}
