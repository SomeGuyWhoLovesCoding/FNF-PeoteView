// JSON -> FVC6 transpiler test. Uses a real chart JSON from the project,
// copied to a temporary folder so the source assets are not modified.
#define CHART_FILE_TEST
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <cstdio>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

static int gFailures = 0;
static int gChecks = 0;
#define CHECK(cond) do { \
	++gChecks; \
	if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++gFailures; } \
} while (0)

static bool readFile(const std::string& path, std::vector<uint8_t>& out) {
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in) return false;
	const std::streamsize n = in.tellg();
	if (n < 0) return false;
	in.seekg(0, std::ios::beg);
	out.resize((size_t)n);
	if (n) in.read(reinterpret_cast<char*>(out.data()), n);
	return in.good() || in.eof();
}

struct NoteFields { double pos, dur; uint32_t idx, type, lane; };

static std::vector<NoteFields> readAllNotes() {
	std::vector<NoteFields> out;
	const int64_t n = core_getLength();
	out.reserve((size_t)(n > 0 ? n : 0));
	for (int64_t i = 0; i < n; ++i) {
		double p = 0.0, d = 0.0;
		uint64_t k = 0;
		if (!core_getNoteFields(i, p, d, k)) break;
		NoteFields f;
		f.pos = p; f.dur = d;
		f.idx = (uint32_t)(k >> 32);
		f.type = (uint32_t)((k >> 8) & 0xFFFFFFull);
		f.lane = (uint32_t)(k & 0xFFull);
		out.push_back(f);
	}
	return out;
}

int main() {
	namespace fs = std::filesystem;
	const fs::path src = "../assets/songs/ao-test/chart.json";
	const fs::path dir = "transpile_tmp";
	std::error_code ec;
	fs::remove_all(dir, ec);
	fs::create_directories(dir, ec);
	CHECK(fs::exists(src));
	fs::copy_file(src, dir / "chart.json", fs::copy_options::overwrite_existing, ec);
	CHECK(!ec);

	const std::string jsonPath = (dir / "chart.json").string();
	const std::string fvcPath = (dir / "chart.fvc").string();
	core_loadChart(jsonPath.c_str());
	const int64_t n = core_getLength();
	CHECK(n > 0);
	CHECK(fs::exists(dir / "chart.fvc"));
	std::vector<uint8_t> bytes;
	CHECK(readFile(fvcPath, bytes));
	CHECK(bytes.size() > 64);
	CHECK(std::memcmp(bytes.data(), "FVC6", 4) == 0);
	CHECK(fvc6::u16At(bytes.data() + 4) == fvc6::kFileVersion);
	CHECK(fvc6::u16At(bytes.data() + 6) == fvc6::kFileHeaderBytes);
	uint32_t shardCount = 0; uint64_t totalNotes = 0;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), shardCount, totalNotes));
	CHECK(totalNotes == (uint64_t)n);
	CHECK(shardCount > 0);
	// Per-second shards: each directory entry is one second and the decoded
	// shard matches its count and its position range.
	uint64_t decoded = 0;
	int64_t prevSec = INT64_MIN;
	std::vector<NoteFields> fromCache;
	for (uint32_t s = 0; s < shardCount; ++s) {
		fvc6::DirEntry e;
		fvc6::dirEntryAt(bytes.data(), s, e);
		CHECK(e.sec > prevSec);
		prevSec = e.sec;
		CHECK(e.noteCount > 0);
		CHECK(std::floor(e.firstPos) == (double)e.sec);
		CHECK(std::floor(e.lastPos) == (double)e.sec);
		CHECK(e.firstPos <= e.lastPos);
		CHECK(e.payloadBytes >= fvc6::kShardHeaderBytes);
		std::vector<ChartNote> shard;
		CHECK(fvc6::decodeShard(bytes.data() + e.payloadOffset, e.payloadBytes, shard));
		CHECK(shard.size() == e.noteCount);
		for (const auto& cn : shard) {
			CHECK(std::floor(cn.pos) == (double)e.sec);
			NoteFields f;
			f.pos = cn.pos; f.dur = cn.dur; f.idx = cn.idx;
			f.type = chart_typeOf(cn); f.lane = chart_laneOf(cn);
			fromCache.push_back(f);
		}
		decoded += e.noteCount;
	}
	CHECK(decoded == totalNotes);
	const std::vector<NoteFields> fromJson = readAllNotes();
	CHECK(fromCache.size() == fromJson.size());
	if (fromCache.size() == fromJson.size()) {
		for (size_t i = 0; i < fromCache.size(); ++i) {
			CHECK(fvc6::dbits(fromCache[i].pos) == fvc6::dbits(fromJson[i].pos));
			CHECK(fvc6::dbits(fromCache[i].dur) == fvc6::dbits(fromJson[i].dur));
			CHECK(fromCache[i].idx == fromJson[i].idx);
			CHECK(fromCache[i].type == fromJson[i].type);
			CHECK(fromCache[i].lane == fromJson[i].lane);
		}
	}
	// ao-test has lane 0 notes and mustHitSection=false AFTER sectionNotes:
	// they belong to strumline 0, not the default side.
	for (const auto& f : fromJson) {
		CHECK(f.pos >= 0.0 && std::isfinite(f.pos));
		CHECK(f.dur >= 0.0 && std::isfinite(f.dur));
		CHECK(f.idx == 0 && f.type == 0 && f.lane == 0);
	}
	for (size_t i = 1; i < fromJson.size(); ++i) CHECK(fromJson[i - 1].pos <= fromJson[i].pos);
	core_destroyChart();

	// Reload the generated .fvc directly without the JSON.
	core_loadChart(fvcPath.c_str());
	CHECK(core_getLength() == n);
	const std::vector<NoteFields> reloaded = readAllNotes();
	CHECK(reloaded.size() == fromJson.size());
	if (reloaded.size() == fromJson.size()) {
		for (size_t i = 0; i < reloaded.size(); ++i) {
			CHECK(fvc6::dbits(reloaded[i].pos) == fvc6::dbits(fromJson[i].pos));
			CHECK(fvc6::dbits(reloaded[i].dur) == fvc6::dbits(fromJson[i].dur));
			CHECK(reloaded[i].idx == fromJson[i].idx);
			CHECK(reloaded[i].type == fromJson[i].type);
			CHECK(reloaded[i].lane == fromJson[i].lane);
		}
	}
	core_destroyChart();

	// Synthetic chart: mustHitSection both before and after sectionNotes,
	// lanes on both strumlines, and numeric note types in the 4th field.
	{
		const fs::path custom = dir / "custom.json";
		std::ofstream cf(custom, std::ios::binary | std::ios::trunc);
		cf << "{\"song\":{\"song\":\"Custom\",\"bpm\":120,\"speed\":1,\"mania\":4,\"notes\":["
		   << "{\"sectionNotes\":[[-500,2,0],[-1000,3,100],[0,0,0,5],[500,2,0],[1000,4,0,2],[1500,7,250,7],[1750,1,-250]],\"mustHitSection\":true},"
		   << "{\"mustHitSection\":false,\"sectionNotes\":[[2000,0,0],[2500,4,0,9],[3000,1,0,3],[3500,6,0,4]]}]}}";
		cf.close();
		core_loadChart(custom.string().c_str());
		// 11 notes: negative-time notes are kept and sorted first. Both the
		// type and lane fields hold the strumline (0/1).
		CHECK(core_getLength() == 11);
		struct Expect { double pos, dur; uint32_t idx, type, lane; };
		const Expect ex[] = {
			{ -1.0, 0.1, 3, 1, 1 }, { -0.5, 0.0, 2, 1, 1 },
			{ 0.0, 0.0, 0, 1, 1 }, { 0.5, 0.0, 2, 1, 1 },
			{ 1.0, 0.0, 0, 0, 0 }, { 1.5, 0.25, 3, 0, 0 },
			{ 1.75, 0.0, 1, 1, 1 }, { 2.0, 0.0, 0, 0, 0 },
			{ 2.5, 0.0, 0, 1, 1 }, { 3.0, 0.0, 1, 0, 0 },
			{ 3.5, 0.0, 2, 1, 1 },
		};
		const std::vector<NoteFields> got = readAllNotes();
		CHECK(got.size() == 11);
		if (got.size() == 11) {
			for (int i = 0; i < 11; ++i) {
				CHECK(fvc6::dbits(got[i].pos) == fvc6::dbits(ex[i].pos));
				CHECK(fvc6::dbits(got[i].dur) == fvc6::dbits(ex[i].dur));
				CHECK(got[i].idx == ex[i].idx);
				CHECK(got[i].type == ex[i].type);
				CHECK(got[i].lane == ex[i].lane);
			}
		}
		core_destroyChart();
		std::vector<uint8_t> customBytes;
		CHECK(readFile((dir / "custom.fvc").string(), customBytes));
		uint32_t csc = 0; uint64_t ctn = 0;
		CHECK(fvc6::parseFile(customBytes.data(), customBytes.size(), csc, ctn));
		CHECK(ctn == 11);
		CHECK(csc == 5); // seconds -1, 0, 1, 2, 3
	}
	// An old FVC5 cache or stale FVC6 v7 cache beside its JSON must be
	// retranspiled to the current FVC6 version.
	{
		const fs::path staleJson = dir / "stale.json";
		const fs::path staleFvc = dir / "stale.fvc";
		{
			std::ofstream jf(staleJson, std::ios::binary | std::ios::trunc);
			jf << "{\"song\":{\"song\":\"Stale\",\"bpm\":120,\"speed\":1,\"mania\":4,\"notes\":["
			   << "{\"sectionNotes\":[[0,0,0],[500,1,0]],\"mustHitSection\":true}]}}";
		}
		auto writeFake = [&](const char* magic, uint8_t ver) {
			std::vector<uint8_t> oldBytes(80, 0);
			std::memcpy(oldBytes.data(), magic, 4);
			oldBytes[4] = ver;
			std::ofstream of(staleFvc, std::ios::binary | std::ios::trunc);
			of.write(reinterpret_cast<const char*>(oldBytes.data()), (std::streamsize)oldBytes.size());
		};
		auto checkRetranspiled = [&]() {
			std::vector<uint8_t> out;
			CHECK(readFile(staleFvc.string(), out));
			CHECK(out.size() > 64);
			CHECK(std::memcmp(out.data(), "FVC6", 4) == 0);
			CHECK(fvc6::u16At(out.data() + 4) == fvc6::kFileVersion);
			uint32_t sc = 0; uint64_t tn = 0;
			CHECK(fvc6::parseFile(out.data(), out.size(), sc, tn));
			CHECK(tn == 2);
			CHECK(sc == 1);
		};
		// FVC5 cache loaded through the .fvc path and the .json path.
		writeFake("FVC5", 3);
		core_loadChart(staleFvc.string().c_str());
		CHECK(core_getLength() == 2);
		core_destroyChart();
		checkRetranspiled();
		writeFake("FVC5", 3);
		core_loadChart(staleJson.string().c_str());
		CHECK(core_getLength() == 2);
		core_destroyChart();
		checkRetranspiled();
		// FVC6 with an outdated version is stale.
		writeFake("FVC6", 7);
		core_loadChart(staleFvc.string().c_str());
		CHECK(core_getLength() == 2);
		core_destroyChart();
		checkRetranspiled();
		writeFake("FVC6", 7);
		core_loadChart(staleJson.string().c_str());
		CHECK(core_getLength() == 2);
		core_destroyChart();
		checkRetranspiled();
	}
	fs::remove_all(dir, ec);
	if (gFailures) {
		std::printf("%d/%d checks failed\n", gFailures, gChecks);
		return 1;
	}
	std::printf("all %d checks passed\n", gChecks);
	return 0;
}
