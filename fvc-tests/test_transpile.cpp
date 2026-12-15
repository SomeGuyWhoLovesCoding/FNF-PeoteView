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
	CHECK(pf.hdr.shardCount > 0);
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		CHECK(pf.dir[i].shardUnits >= fvc6::kShardUnitsMin);
		CHECK(pf.dir[i].shardUnits <= fvc6::kShardUnitsMax);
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
		if (i) {
			double pp = 0.0, dd = 0.0;
			uint64_t kk = 0;
			CHECK(core_getNoteFields(i - 1, pp, dd, kk));
			CHECK(pp <= p);
		}
	}
	core_destroyChart();
	fs::remove_all(dir, ec);
	if (gFailures) {
		std::printf("%d/%d checks failed\n", gFailures, gChecks);
		return 1;
	}
	std::printf("all %d checks passed\n", gChecks);
	return 0;
}
