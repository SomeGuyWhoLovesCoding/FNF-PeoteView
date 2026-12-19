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
//   - Output notes are written one 1-second shard at a time, so all 1.8B
//     notes never exist in RAM at once.
//
// Decode-memory note:
//   The old global-spread monster placed every note on one uniform tick gap.
//   That let decodeFileStreamChunked use its single-gap fused path (~9.5 MiB
//   peak for 1.5B notes). This local repeat keeps source chords (equal
//   positions) and per-interval gaps, so chunked decode falls back to
//   decoding one whole shard at a time (~695 MiB peak for this chart), and
//   seek/store loads one ~27M-note shard (~704 MiB peak). It never loads all
//   1.8B notes at once.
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

struct ShardRange {
	int64_t second = 0;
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

static uint64_t collectGlobalDur(const std::vector<Note>& notes, std::vector<uint64_t>& out) {
	out.clear();
	for (const Note& n : notes) {
		if (n.dur > 0.0) out.push_back(fvc6::bitsOf(n.dur));
	}
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return (uint64_t)out.size();
}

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

	double subPos(size_t gi, uint64_t j) const {
		return fvc6::posOfTick(subTick(gi, j));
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
	const uint64_t sourceTickSpan = (uint64_t)prevTick - (uint64_t)firstTick;
	if (sourceTickSpan > (uint64_t)std::numeric_limits<int64_t>::max()) {
		std::fprintf(stderr, "Source tick range is too wide.\n");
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

	// Count notes per 1-second output shard without materializing them.
	std::vector<uint64_t> secCounts((size_t)seekCount64, 0);
	for (size_t gi = 0; gi < groups.size(); ++gi) {
		const Group& g = groups[gi];
		for (uint64_t j = 0; j < multiplier; ++j) {
			const int64_t tick = plan.subTick(gi, j);
			int64_t sec = 0;
			if (!fvc6::secondOfPos(fvc6::posOfTick(tick), sec)
					|| sec < baseSecond || sec > lastSecond) {
				std::fprintf(stderr, "Output position out of range.\n");
				return 1;
			}
			const uint64_t b = (uint64_t)(sec - baseSecond);
			if (g.count > std::numeric_limits<uint64_t>::max() - secCounts[(size_t)b]) {
				std::fprintf(stderr, "Shard note count overflow.\n");
				return 1;
			}
			secCounts[(size_t)b] += g.count;
		}
	}
	std::vector<ShardRange> ranges;
	ranges.reserve((size_t)seekCount64);
	uint64_t firstIndex = 0;
	uint64_t maxShardNotes = 0;
	for (uint64_t b = 0; b < seekCount64; ++b) {
		const uint64_t count = secCounts[(size_t)b];
		if (count == 0) continue;
		ShardRange r;
		r.second = baseSecond + (int64_t)b;
		r.count = count;
		ranges.push_back(r);
		firstIndex += count;
		if (count > maxShardNotes) maxShardNotes = count;
	}
	if (firstIndex != totalNotes || ranges.empty()) {
		std::fprintf(stderr, "Shard count mismatch: %llu vs %llu.\n",
			(unsigned long long)firstIndex, (unsigned long long)totalNotes);
		return 1;
	}
	if (ranges.size() > 0xFFFFFFFFull) {
		std::fprintf(stderr, "Too many shards.\n");
		return 1;
	}
	const int64_t minSourceGap = groups.size() > 1 ? plan.spanTicks(0) : 0;
	int64_t smallestGap = minSourceGap > 0 ? minSourceGap : std::numeric_limits<int64_t>::max();
	for (size_t gi = 0; gi + 1 < groups.size(); ++gi) {
		const int64_t gap = groups[gi + 1].tick - groups[gi].tick;
		if (gap > 0 && gap < smallestGap) smallestGap = gap;
	}
	std::printf("groups: %zu unique source positions, %zu notes\n", groups.size(), source.size());
	std::printf("amplify: %llu x %zu = %llu notes (local granular repeat)\n",
		(unsigned long long)multiplier, source.size(), (unsigned long long)totalNotes);
	std::printf("shards: %zu (1 s each), seconds %lld..%lld, max notes/shard: %llu\n",
		ranges.size(), (long long)baseSecond, (long long)lastSecond,
		(unsigned long long)maxShardNotes);
	if (smallestGap != std::numeric_limits<int64_t>::max()) {
		std::printf("finest original unique gap: %.12g s -> nominal split step %.12g ns\n",
			(double)smallestGap * 1e-13,
			(double)smallestGap * 1e-4 / (double)multiplier);
	}
	std::printf("time range: %.17g .. %.17g s\n",
		fvc6::posOfTick(firstTick), fvc6::posOfTick(finalTick));
	std::fflush(stdout);

	std::vector<uint64_t> globalDur;
	collectGlobalDur(source, globalDur);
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

	std::vector<uint64_t> seekOffsets((size_t)seekCount, 0);
	uint64_t cursor = shardStartOffset;
	std::vector<uint8_t> blob;
	fvc6::FileShardMeta meta;
	const uint64_t* gdur = globalDur.empty() ? nullptr : globalDur.data();

	std::vector<Note> shardNotes;
	try {
		shardNotes.reserve((size_t)maxShardNotes);
	} catch (...) {
		std::fprintf(stderr, "Cannot reserve %llu notes for one shard.\n",
			(unsigned long long)maxShardNotes);
		return 1;
	}

	size_t rangeIndex = 0;
	int64_t prevOutTick = std::numeric_limits<int64_t>::min();
	auto flushShard = [&]() -> bool {
		if (rangeIndex >= ranges.size()) {
			std::fprintf(stderr, "Extra notes after the last shard.\n");
			return false;
		}
		const ShardRange& r = ranges[rangeIndex];
		if ((uint64_t)shardNotes.size() != r.count) {
			std::fprintf(stderr, "Shard note count mismatch at second %lld: %zu vs %llu.\n",
				(long long)r.second, shardNotes.size(), (unsigned long long)r.count);
			return false;
		}
		const double basePos = (double)r.second;
		const double endPos = basePos + 1.0;
		// Use one encode thread. The core's worker threads allocate large
		// thread-local plane scratch and repeated shard calls would otherwise
		// accumulate several GB of peak working set over 91 huge shards.
		if (!fvc6::encodeFileShard(shardNotes.data(), shardNotes.size(), basePos,
				gdur, globalDur.size(), blob, meta, endPos, 8, 1)) {
			std::fprintf(stderr, "encodeFileShard failed for second %lld.\n",
				(long long)r.second);
			return false;
		}
		if (blob.empty() || (uint64_t)blob.size() > fvc6::kMaxNoteCount
				|| cursor > fvc6::kMaxNoteCount
				|| (uint64_t)blob.size() > fvc6::kMaxNoteCount - cursor) {
			std::fprintf(stderr, "Shard %lld makes the file too large.\n",
				(long long)r.second);
			return false;
		}
		const uint64_t bucket = (uint64_t)(r.second - baseSecond);
		if (bucket >= seekCount) {
			std::fprintf(stderr, "Invalid seek bucket for second %lld.\n",
				(long long)r.second);
			return false;
		}
		if (seekOffsets[(size_t)bucket] == 0) seekOffsets[(size_t)bucket] = cursor;
		if (!writeAll(outFile, blob.data(), blob.size())) {
			std::fprintf(stderr, "Write failed at second %lld.\n", (long long)r.second);
			return false;
		}
		cursor += blob.size();
		++rangeIndex;
		shardNotes.clear();
		const PeakMem pm = readPeakMem();
		const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		std::printf("  shard [%zu/%zu] sec %lld: %llu notes, %zu bytes, file %llu B, peak %.1f MiB, %.1fs\n",
			rangeIndex, ranges.size(), (long long)r.second,
			(unsigned long long)r.count, blob.size(),
			(unsigned long long)cursor, mb(pm.peakWorking), elapsed);
		std::fflush(stdout);
		return true;
	};

	uint64_t written = 0;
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
			for (uint64_t k = 0; k < g.count; ++k) {
				Note out = source[(size_t)(g.start + k)];
				out.pos = pos;
				shardNotes.push_back(out);
				++written;
				if (rangeIndex < ranges.size()
						&& (uint64_t)shardNotes.size() > ranges[rangeIndex].count) {
					std::fprintf(stderr, "Shard overflow at second %lld.\n",
						(long long)ranges[rangeIndex].second);
					genOk = false;
					break;
				}
				if (rangeIndex < ranges.size()
						&& (uint64_t)shardNotes.size() == ranges[rangeIndex].count) {
					if (!flushShard()) { genOk = false; break; }
				}
			}
		}
	}
	if (!genOk) return 1;
	if (rangeIndex != ranges.size() || !shardNotes.empty() || written != totalNotes) {
		std::fprintf(stderr, "Final note count mismatch: wrote %llu / %llu, shards %zu / %zu.\n",
			(unsigned long long)written, (unsigned long long)totalNotes,
			rangeIndex, ranges.size());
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
	fh.shardCount = (uint32_t)ranges.size();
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
	if (pf.hdr.noteCount != totalNotes || (size_t)pf.hdr.shardCount != ranges.size()) {
		std::fprintf(stderr, "Generated file header mismatch.\n");
		return 1;
	}

	// Release the largest write buffer before verification allocates decoded notes.
	std::vector<Note>().swap(shardNotes);

	if (verify) {
		std::printf("verifying every shard and note...\n");
		std::fflush(stdout);
		std::vector<Note> decoded;
		try {
			decoded.reserve((size_t)maxShardNotes);
		} catch (...) {
			std::fprintf(stderr, "Cannot reserve %llu notes for verification.\n",
				(unsigned long long)maxShardNotes);
			return 1;
		}
		size_t vgi = 0;
		uint64_t vj = 0;
		uint64_t vk = 0;
		uint64_t checked = 0;
		size_t cachedGi = SIZE_MAX;
		uint64_t cachedJ = 0;
		double cachedPos = 0.0;
		for (size_t s = 0; s < ranges.size(); ++s) {
			const fvc6::DirEntry& e = pf.dir[s];
			if (!fvc6::decodeFileShard(mapped.data() + pf.offsets[s],
					(size_t)e.compressedBytes, e, decoded)) {
				std::fprintf(stderr, "Verify decode failed at shard %zu.\n", s);
				return 1;
			}
			if ((uint64_t)decoded.size() != ranges[s].count) {
				std::fprintf(stderr, "Verify count mismatch at shard %zu.\n", s);
				return 1;
			}
			for (const Note& got : decoded) {
				if (vgi >= groups.size()) {
					std::fprintf(stderr, "Verify ran past source groups.\n");
					return 1;
				}
				const Group& g = groups[vgi];
				if (vgi != cachedGi || vj != cachedJ) {
					cachedGi = vgi;
					cachedJ = vj;
					cachedPos = plan.subPos(vgi, vj);
				}
				const double wantPos = cachedPos;
				const Note& src = source[(size_t)(g.start + vk)];
				if (fvc6::bitsOf(got.pos) != fvc6::bitsOf(wantPos)
						|| fvc6::bitsOf(got.dur) != fvc6::bitsOf(src.dur)
						|| got.idx != src.idx || got.kindLo != src.kindLo) {
					std::fprintf(stderr, "Verify mismatch at shard %zu note %llu (group %zu j %llu k %llu).\n",
						s, (unsigned long long)(checked), vgi,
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
		std::printf("all %llu notes verified in %zu shards (peak %.1f MiB, %.1fs)\n",
			(unsigned long long)totalNotes, ranges.size(), mb(pm.peakWorking),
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
