// JSON -> FVC6 transpiler test. Uses a real chart JSON from the project,
// copied to a temporary folder so the source assets are not modified.
#define CHART_FILE_TEST
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <cstdio>
#include <cstring>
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
	core_loadChart(jsonPath.c_str());
	const int64_t n = core_getLength();
	CHECK(n > 0);
	CHECK(fs::exists(dir / "chart.fvc"));
	std::vector<uint8_t> bytes;
	CHECK(readFile((dir / "chart.fvc").string(), bytes));
	CHECK(bytes.size() > 64);
	CHECK(std::memcmp(bytes.data(), "FVC6", 4) == 0);
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.noteCount == (uint64_t)n);
	CHECK(pf.hdr.ver == fvc6::kFileVersion);
	CHECK(pf.hdr.shardCount > 0);
	CHECK(!pf.seekShards.empty());
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		CHECK(pf.dir[i].shardUnits >= fvc6::kShardUnitsMin);
		CHECK(pf.dir[i].shardUnits <= fvc6::kShardUnitsMax);
		CHECK(fvc6::shardSecondsOf(pf.dir[i]) <= 2.0);
	}

	// Reload the generated .fvc directly.
	core_loadChart((dir / "chart.fvc").string().c_str());
	CHECK(core_getLength() == n);
	for (int64_t i = 0; i < n; ++i) {
		double p = 0.0, d = 0.0;
		uint64_t k = 0;
		CHECK(core_getNoteFields(i, p, d, k));
		CHECK(std::isfinite(p) && p >= 0.0);
		CHECK(std::isfinite(d) && d >= 0.0);
		// ao-test has lane 0 notes and mustHitSection=false AFTER
		// sectionNotes: they belong to strumline 0, not the default side.
		CHECK(((k >> 32) & 0xFFFFFFFFull) == 0);
		CHECK(((k >> 8) & 0xFFFFFFull) == 0);
		CHECK((k & 0xFFull) == 0);
		if (i) {
			double pp = 0.0, dd = 0.0;
			uint64_t kk = 0;
			CHECK(core_getNoteFields(i - 1, pp, dd, kk));
			CHECK(pp <= p);
		}
	}
	core_destroyChart();

	// Synthetic chart: mustHitSection both before and after sectionNotes,
	// lanes on both strumlines, and numeric note types in the 4th field.
	{
		const fs::path custom = dir / "custom.json";
		std::ofstream cf(custom, std::ios::binary | std::ios::trunc);
		cf << "{\"song\":{\"song\":\"Custom\",\"bpm\":120,\"speed\":1,\"mania\":4,\"notes\":["
		   << "{\"sectionNotes\":[[0,0,0,5],[500,2,0],[1000,4,0,2],[1500,7,250,7]],\"mustHitSection\":true},"
		   << "{\"mustHitSection\":false,\"sectionNotes\":[[2000,0,0],[2500,4,0,9],[3000,1,0,3],[3500,6,0,4]]}]}}";
		cf.close();
		core_loadChart(custom.string().c_str());
		CHECK(core_getLength() == 8);
		struct Expect { double pos, dur; uint32_t idx, type, lane; };
		const Expect ex[] = {
			{ 0.0, 0.0, 0, 5, 1 }, { 0.5, 0.0, 2, 0, 1 },
			{ 1.0, 0.0, 0, 2, 0 }, { 1.5, 0.25, 3, 7, 0 },
			{ 2.0, 0.0, 0, 0, 0 }, { 2.5, 0.0, 0, 9, 1 },
			{ 3.0, 0.0, 1, 3, 0 }, { 3.5, 0.0, 2, 4, 1 },
		};
		for (int64_t i = 0; i < 8; ++i) {
			double p = 0.0, d = 0.0;
			uint64_t k = 0;
			CHECK(core_getNoteFields(i, p, d, k));
			const uint32_t idx = (uint32_t)(k >> 32);
			const uint32_t type = (uint32_t)((k >> 8) & 0xFFFFFFull);
			const uint32_t lane = (uint32_t)(k & 0xFFull);
			CHECK(fvc6::bitsOf(p) == fvc6::bitsOf(ex[i].pos));
			CHECK(fvc6::bitsOf(d) == fvc6::bitsOf(ex[i].dur));
			CHECK(idx == ex[i].idx);
			CHECK(type == ex[i].type);
			CHECK(lane == ex[i].lane);
		}
		core_destroyChart();
		std::vector<uint8_t> customBytes;
		CHECK(readFile((dir / "custom.fvc").string(), customBytes));
		fvc6::ParsedFile cpf;
		CHECK(fvc6::parseFile(customBytes.data(), customBytes.size(), cpf));
		CHECK(!cpf.seekShards.empty());
		CHECK(cpf.hdr.shardCount >= 2);
	}
	fs::remove_all(dir, ec);
	if (gFailures) {
		std::printf("%d/%d checks failed\n", gFailures, gChecks);
		return 1;
	}
	std::printf("all %d checks passed\n", gChecks);
	return 0;
}
