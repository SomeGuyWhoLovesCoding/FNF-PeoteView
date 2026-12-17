// Generate a billion-note FVC6 "spam monster" from an existing chart.
//
// The script reads the input chart, repeats its note fields 640 times, and
// spreads all notes evenly over the original time span on the file's exact
// 1e-13 s tick granule. At 640 copies the granule is 596,771 ticks
// (59.6771 ns), much finer than the original spam spacing.
//
// The original chart has 2,359,436 notes, so 640 copies gives 1,510,039,040
// notes. Spreading them over the original 90.115 s span gives about
// 16.756 million notes per 1-second shard; v10 shard counts and offsets are
// 64-bit with no smaller per-shard note cap. Shards are encoded and written
// one at a time, so the full note list never has to live in RAM.
//
// Usage:
//   generate_billion_monster [input.fvc] [output.fvc] [multiplier] [--verify]
// Defaults: the a-random-bambi-fantrack chart.fvc, its chart-monster.fvc
// sibling, multiplier 640. --verify decodes every written shard and checks
// every note against the generator formula.

#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../../src/underlying/data/chart/chart_file_core.cpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

namespace {

using fvc6::Note;

static bool readAll(const std::string& path, std::vector<uint8_t>& out) {
	std::ifstream in(path, std::ios::binary);
	if (!in) return false;
			out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	return !in.bad();
}

struct PartialFileGuard {
	std::string path;
	bool keep = false;
	~PartialFileGuard() {
		if (!keep && !path.empty()) std::remove(path.c_str());
	}
};

struct ShardRange {
	int64_t second = 0;
	uint64_t first = 0;
	uint64_t count = 0;
};

struct TickPlan {
	int64_t startTick = 0;
	int64_t gapTicks = 0;
	uint64_t totalNotes = 0;

	bool tickAt(uint64_t index, int64_t& tick) const {
		if (gapTicks <= 0) return false;
		const uint64_t uGap = (uint64_t)gapTicks;
		if (index > std::numeric_limits<uint64_t>::max() / uGap) return false;
		const uint64_t delta = index * uGap;
		if (startTick >= 0) {
			if (delta > (uint64_t)(std::numeric_limits<int64_t>::max() - startTick)) return false;
			tick = startTick + (int64_t)delta;
			return true;
		}
		const uint64_t neg = (uint64_t)(-(startTick + 1)) + 1u;
		if (delta < neg) {
			const uint64_t mag = neg - delta;
			tick = (mag == (1ull << 63)) ? std::numeric_limits<int64_t>::min() : -(int64_t)mag;
			return true;
		}
		const uint64_t pos = delta - neg;
		if (pos > (uint64_t)std::numeric_limits<int64_t>::max()) return false;
		tick = (int64_t)pos;
		return true;
	}
	bool posOfIndex(uint64_t index, double& pos) const {
		int64_t tick = 0;
		if (!tickAt(index, tick)) return false;
		pos = fvc6::posOfTick(tick);
		return true;
	}
	bool secondOfIndex(uint64_t index, int64_t& sec) const {
		double pos = 0.0;
		if (!posOfIndex(index, pos)) return false;
		return fvc6::secondOfPos(pos, sec);
	}
};

static bool findFirstIndexAtOrAfterSecond(const TickPlan& plan, int64_t targetSecond,
										   uint64_t& outIndex) {
	uint64_t lo = 0, hi = plan.totalNotes;
	while (lo < hi) {
		const uint64_t mid = lo + (hi - lo) / 2;
		int64_t sec = 0;
		if (!plan.secondOfIndex(mid, sec)) return false;
		if (sec < targetSecond) lo = mid + 1;
		else hi = mid;
	}
	outIndex = lo;
	return true;
}

static uint64_t collectGlobalDur(const std::vector<Note>& notes, std::vector<uint64_t>& out) {
	out.clear();
	out.reserve(std::min<size_t>(notes.size(), 1024));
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

static bool writeAll(std::ofstream& out, const uint8_t* p, size_t n) {
	if (n == 0) return true;
	out.write(reinterpret_cast<const char*>(p), (std::streamsize)n);
	return out.good();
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

static bool decodeAndCompareShard(const uint8_t* data, const fvc6::ParsedFile& pf,
								  uint32_t shardIndex, const ShardRange& range,
								  const TickPlan& plan, const std::vector<Note>& source,
								  std::vector<Note>& decoded) {
	const fvc6::DirEntry& e = pf.dir[shardIndex];
	if (!fvc6::decodeFileShard(data + pf.offsets[shardIndex], (size_t)e.compressedBytes, e, decoded))
		return false;
	if ((uint64_t)decoded.size() != range.count) return false;
	const uint64_t sourceCount = (uint64_t)source.size();
	for (uint64_t j = 0; j < range.count; ++j) {
		const uint64_t g = range.first + j;
		double expectedPos = 0.0;
		if (!plan.posOfIndex(g, expectedPos)) return false;
		const Note& want = source[(size_t)(g % sourceCount)];
		const Note& got = decoded[(size_t)j];
		if (fvc6::bitsOf(got.pos) != fvc6::bitsOf(expectedPos)) return false;
		if (fvc6::bitsOf(got.dur) != fvc6::bitsOf(want.dur)) return false;
		if (got.idx != want.idx) return false;
		if (got.kindLo != want.kindLo) return false;
	}
	return true;
}

} // namespace

int main(int argc, char** argv) {
	std::string inputPath = "bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc";
	std::string outputPath = "bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-monster.fvc";
	uint64_t multiplier = 640;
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

	const auto t0 = std::chrono::steady_clock::now();
	std::vector<uint8_t> inputBytes;
	if (!readAll(inputPath, inputBytes)) {
		std::fprintf(stderr, "Cannot read input: %s\n", inputPath.c_str());
		return 1;
	}
	std::vector<Note> source;
	if (!fvc6::decodeFile(inputBytes.data(), inputBytes.size(), source) || source.empty()) {
		std::fprintf(stderr, "Cannot decode input chart: %s\n", inputPath.c_str());
		return 1;
	}
	std::printf("input: %s (%zu bytes, %zu notes, %.17g .. %.17g s)\n",
		inputPath.c_str(), inputBytes.size(), source.size(), source.front().pos, source.back().pos);

	int64_t startTick = 0, endTick = 0;
	if (!fvc6::tickOfPos(source.front().pos, startTick)
			|| !fvc6::tickOfPos(source.back().pos, endTick) || endTick <= startTick) {
		std::fprintf(stderr, "Input chart endpoints are not on the 1e-13 s tick grid.\n");
		return 1;
	}
	const uint64_t sourceCount = (uint64_t)source.size();
	if (multiplier > std::numeric_limits<uint64_t>::max() / sourceCount) {
		std::fprintf(stderr, "Multiplier overflows note count.\n");
		return 1;
	}
	TickPlan plan;
	plan.startTick = startTick;
	plan.totalNotes = sourceCount * multiplier;
	if (plan.totalNotes < 2) {
		std::fprintf(stderr, "Need at least two notes.\n");
		return 1;
	}
	if (plan.totalNotes - 1 > (uint64_t)std::numeric_limits<int64_t>::max()) {
		std::fprintf(stderr, "Too many notes for tick spacing.\n");
		return 1;
	}
	const uint64_t spanTicksU = (uint64_t)endTick - (uint64_t)startTick;
	if (spanTicksU == 0 || spanTicksU > (uint64_t)std::numeric_limits<int64_t>::max()) {
		std::fprintf(stderr, "Tick span is out of range.\n");
		return 1;
	}
	const int64_t spanTicks = (int64_t)spanTicksU;
	plan.gapTicks = spanTicks / (int64_t)(plan.totalNotes - 1);
	if (plan.gapTicks <= 0) {
		std::fprintf(stderr, "Granule step is not positive.\n");
		return 1;
	}
	int64_t lastTick = 0;
	if (!plan.tickAt(plan.totalNotes - 1, lastTick) || lastTick > endTick) {
		std::fprintf(stderr, "Tick plan is out of range.\n");
		return 1;
	}
	std::printf("spam copies: %llu x %zu = %llu notes\n",
		(unsigned long long)multiplier, source.size(), (unsigned long long)plan.totalNotes);
	std::printf("granule: %lld ticks = %.12g s (%.4f ns), span %.12g s (%.12g .. %.12g)\n",
		(long long)plan.gapTicks, (double)plan.gapTicks * 1e-13,
		(double)plan.gapTicks * 1e-4, (double)spanTicks * 1e-13,
		fvc6::posOfTick(startTick), fvc6::posOfTick(lastTick));

	int64_t baseSecond = 0, lastSecond = 0;
	if (!fvc6::secondOfPos(fvc6::posOfTick(startTick), baseSecond)
			|| !fvc6::secondOfPos(fvc6::posOfTick(lastTick), lastSecond)
			|| lastSecond < baseSecond) {
		std::fprintf(stderr, "Invalid shard second range.\n");
		return 1;
	}
	const uint64_t seekCount64 = (uint64_t)(lastSecond - baseSecond) + 1;
	if (seekCount64 > (fvc6::kMaxNoteCount - sizeof(fvc6::FileHeader)) / 8ull
			|| seekCount64 > 0xFFFFFFFFull) {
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

	std::vector<ShardRange> ranges;
	ranges.reserve((size_t)seekCount64);
	for (int64_t sec = baseSecond; sec <= lastSecond; ++sec) {
		uint64_t lo = 0, hi = 0;
		if (!findFirstIndexAtOrAfterSecond(plan, sec, lo)
				|| !findFirstIndexAtOrAfterSecond(plan, sec + 1, hi) || hi < lo) {
			std::fprintf(stderr, "Cannot locate shard %lld.\n", (long long)sec);
			return 1;
		}
		if (hi == lo) continue;
		const uint64_t count = hi - lo;
		if (count > fvc6::kMaxNoteCount) {
			std::fprintf(stderr, "Shard %lld has too many notes.\n", (long long)sec);
			return 1;
		}
		ShardRange r;
		r.second = sec;
		r.first = lo;
		r.count = count;
		ranges.push_back(r);
	}
	if (ranges.empty() || ranges.size() > 0xFFFFFFFFull) {
		std::fprintf(stderr, "No valid shards.\n");
		return 1;
	}
	uint64_t countSum = 0;
	uint64_t maxShard = 0;
	for (const ShardRange& r : ranges) {
		countSum += r.count;
		maxShard = std::max(maxShard, r.count);
	}
	if (countSum != plan.totalNotes) {
		std::fprintf(stderr, "Shard count mismatch.\n");
		return 1;
	}
	std::printf("shards: %zu, buckets: %u, max notes/shard: %llu\n",
		ranges.size(), seekCount, (unsigned long long)maxShard);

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
	std::vector<Note> shardNotes;
	std::vector<uint8_t> blob;
	fvc6::FileShardMeta meta;
	size_t shardNumber = 0;
	double prepSec = 0.0, encodeSec = 0.0, writeSec = 0.0;
	auto lastPrint = std::chrono::steady_clock::now();
	for (const ShardRange& range : ranges) {
		const auto tPrep0 = std::chrono::steady_clock::now();
		shardNotes.resize((size_t)range.count);
		for (uint64_t j = 0; j < range.count; ++j) {
			const uint64_t g = range.first + j;
			Note n = source[(size_t)(g % sourceCount)];
			double pos = 0.0;
			if (!plan.posOfIndex(g, pos)) {
				std::fprintf(stderr, "Position calculation failed at note %llu.\n",
					(unsigned long long)g);
				return 1;
			}
			n.pos = pos;
			shardNotes[(size_t)j] = n;
		}
		const double basePos = (double)range.second;
		const double endPos = basePos + 1.0;
		const auto tEnc0 = std::chrono::steady_clock::now();
		prepSec += std::chrono::duration<double>(tEnc0 - tPrep0).count();
		if (!fvc6::encodeFileShard(shardNotes.data(), shardNotes.size(), basePos,
				globalDur.empty() ? nullptr : globalDur.data(), globalDur.size(), blob, meta,
				endPos, 8)) {
			std::fprintf(stderr, "encodeFileShard failed for second %lld.\n",
				(long long)range.second);
			return 1;
		}
		const auto tWrite0 = std::chrono::steady_clock::now();
		encodeSec += std::chrono::duration<double>(tWrite0 - tEnc0).count();
		if (blob.empty() || (uint64_t)blob.size() > fvc6::kMaxNoteCount
				|| cursor > fvc6::kMaxNoteCount
				|| (uint64_t)blob.size() > fvc6::kMaxNoteCount - cursor) {
			std::fprintf(stderr, "Shard %lld makes the file too large.\n",
				(long long)range.second);
			return 1;
		}
		const uint64_t bucket = (uint64_t)(range.second - baseSecond);
		if (bucket >= seekCount || seekOffsets[(size_t)bucket] != 0) {
			std::fprintf(stderr, "Invalid seek bucket for second %lld.\n",
				(long long)range.second);
			return 1;
		}
		seekOffsets[(size_t)bucket] = cursor;
		if (!writeAll(outFile, blob.data(), blob.size())) {
			std::fprintf(stderr, "Write failed at second %lld.\n", (long long)range.second);
			return 1;
		}
		writeSec += std::chrono::duration<double>(std::chrono::steady_clock::now() - tWrite0).count();
		cursor += blob.size();
		++shardNumber;
		const auto now = std::chrono::steady_clock::now();
		const double sincePrint = std::chrono::duration<double>(now - lastPrint).count();
		if (sincePrint >= 1.0 || shardNumber == ranges.size()) {
			const double elapsed = std::chrono::duration<double>(now - t0).count();
			std::printf("  [%zu/%zu] sec %lld: %llu notes, %zu bytes, file %llu B, %.1fs\n",
				shardNumber, ranges.size(), (long long)range.second,
				(unsigned long long)range.count, blob.size(),
				(unsigned long long)cursor, elapsed);
			std::fflush(stdout);
			lastPrint = now;
		}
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
	fh.noteCount = plan.totalNotes;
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
	if (pf.hdr.noteCount != plan.totalNotes || (size_t)pf.hdr.shardCount != ranges.size()) {
		std::fprintf(stderr, "Generated file header mismatch.\n");
		return 1;
	}

	if (verify) {
		std::printf("verifying every shard and note...\n");
		std::fflush(stdout);
		std::vector<Note> decoded;
		for (size_t s = 0; s < ranges.size(); ++s) {
			if (!decodeAndCompareShard(mapped.data(), pf, (uint32_t)s,
					ranges[s], plan, source, decoded)) {
				std::fprintf(stderr, "Verification failed at shard %zu (second %lld).\n",
					s, (long long)ranges[s].second);
				return 1;
			}
		}
		const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		std::printf("all %llu notes verified in %zu shards (%.1fs)\n",
			(unsigned long long)plan.totalNotes, ranges.size(), elapsed);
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
	const double totalSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	std::printf("wrote %s: %llu bytes, %llu notes, %u shards, verified parse\n",
		outputPath.c_str(), (unsigned long long)cursor, (unsigned long long)plan.totalNotes,
		pf.hdr.shardCount);
	std::printf("encode path: prep=%.3f s encodeFileShard=%.3f s write=%.3f s total=%.3f s\n",
		prepSec, encodeSec, writeSec, totalSec);
	return 0;
}
