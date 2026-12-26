// Chart extern note-field and note-tool tests.
//
// These are the C++ conversions of the Haxe lines removed from MetaNote.hx,
// MetaNoteCmd.hx, EditorEditSystem.hx and StrumlineNoteInteraction.hx:
//   * MetaNote kind packing / unpacking (including the default lane route);
//   * MetaNote / MetaNoteCmd field decoding and same-note comparison;
//   * ms <-> seconds note-position and note-duration conversions;
//   * editor snap / hold-duration clamp / hold-from-cursor math;
//   * editorReplaceNote and editorNoteType note-tool operations;
//   * the whole chart loop through the new uncompressed FVC7 save/load path.
#define _CRT_SECURE_NO_WARNINGS
#define CHART_FILE_NO_TRANSPILER
#define CHART_FILE_TEST
#include "../chart_file_core.cpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

static int gChecks = 0;
static int gFailures = 0;
#define CHECK(cond) do { ++gChecks; if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++gFailures; } } while (0)

static fvc7::Note mk(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
	fvc7::Note n;
	n.pos = pos; n.dur = dur; n.idx = idx; n.type = type; n.lane = lane;
	return n;
}

// ---------------------------------------------------------------------------
// MetaNote.hx conversions
// ---------------------------------------------------------------------------
static void testKindPacking() {
	// Constructor with explicit lane: (index << 32) | (type << 8) | lane.
	CHECK(core_packNoteKind(0, 0, 0) == 0);
	CHECK(core_packNoteKind(3, 5, 1) == ((int64_t)3 << 32 | (int64_t)5 << 8 | 1));
	CHECK(core_packNoteKind(123456, 0xABCDEF, 7) == ((int64_t)123456 << 32 | (int64_t)0xABCDEF << 8 | 7));
	// Default lane route (lane < 0): type 0 -> strumline 0, else strumline 1.
	CHECK(core_kindLane(core_packNoteKind(2, 0, -1)) == 0);
	CHECK(core_kindLane(core_packNoteKind(2, 1, -1)) == 1);
	CHECK(core_kindLane(core_packNoteKind(2, 99, -1)) == 1);
	// Field masking mirrors the Haxe masks (type & 0xFFFFFF, lane & 0xFF).
	CHECK(core_kindType(core_packNoteKind(0, 0x1FFFFFF, 0)) == 0xFFFFFF);
	CHECK(core_kindLane(core_packNoteKind(0, 0, 0x1FF)) == 0xFF);
	// The high 32 bits are the full unsigned index, including the sign bit of
	// the Int64 kind word (Haxe masked the HIGH 32 bits BEFORE shifting).
	CHECK(core_kindIndex((int64_t)0x80000001u << 32 | 0x1234) == (int32_t)0x80000001u);
	CHECK(core_kindIndex((int64_t)0xFFFFFFFFu << 32 | 0xFF) == -1);
	CHECK(core_kindType((int64_t)0xFFFFFFFFu << 32 | 0xFFFFFF00 | 0x12) == 0xFFFFFF);
	CHECK(core_kindLane((int64_t)0xFFFFFFFFu << 32 | 0xFFFFFF00 | 0x12) == 0x12);
	// Round-trip every field combination.
	for (uint32_t idx = 0; idx < 5; ++idx) {
		for (uint32_t type = 0; type < 4; ++type) {
			for (uint32_t lane = 0; lane < 3; ++lane) {
				const int64_t k = core_packNoteKind((int)idx, (int)type, (int)lane);
				CHECK(core_kindIndex(k) == (int32_t)idx);
				CHECK(core_kindType(k) == (int32_t)type);
				CHECK(core_kindLane(k) == (int32_t)lane);
			}
		}
	}
}

static void testTimeConversions() {
	// MetaNote.floatToMetaNotePosition / metaNotePositionToSongTime
	CHECK(core_msToNotePosition(0.0) == 0.0);
	CHECK(core_msToNotePosition(1000.0) == 1.0);
	CHECK(core_msToNotePosition(1500.0) == 1.5);
	CHECK(core_msToNotePosition(1234.0) == 1.234);
	CHECK(core_notePositionToMs(1.234) == 1234.0);
	CHECK(core_notePositionToMs(core_msToNotePosition(98765.0)) == 98765.0);
	// MetaNote.intToMetaNoteDuration / floatDurationToInt
	CHECK(core_msToNoteDuration(500.0) == 0.5);
	CHECK(core_msToNoteDuration(16777215.0) == 16777.215);
	CHECK(core_noteDurationToMs(0.5) == 500.0);
	CHECK(core_noteDurationToMs(core_msToNoteDuration(2500.0)) == 2500.0);
	// MetaNoteCmd.setFields decoding path.
	const double pos = core_msToNotePosition(2500.0);
	const double dur = core_msToNoteDuration(750.0);
	const int64_t kind = core_packNoteKind(2, 3, 1);
	CHECK(pos == 2.5 && dur == 0.75);
	CHECK(core_kindIndex(kind) == 2 && core_kindType(kind) == 3 && core_kindLane(kind) == 1);
}

// ---------------------------------------------------------------------------
// StrumlineNoteInteraction.hx conversions (snap / hold duration)
// ---------------------------------------------------------------------------
static void testHoldMath() {
	// snapTime: step <= 0 leaves the time alone; otherwise round to step.
	CHECK(core_editorSnapTimeMs(1234.0, 0.0) == 1234.0);
	CHECK(core_editorSnapTimeMs(1234.0, -5.0) == 1234.0);
	CHECK(core_editorSnapTimeMs(1234.0, 100.0) == 1200.0);
	CHECK(core_editorSnapTimeMs(1250.0, 100.0) == 1300.0); // Haxe Math.round(12.5) = 13
	CHECK(core_editorSnapTimeMs(1150.0, 100.0) == 1200.0);
	CHECK(core_editorSnapTimeMs(-250.0, 100.0) == -200.0); // Haxe Math.round(-2.5) = -2

	// setHoldDuration: round to step, clamp to [0, 16777215].
	CHECK(core_editorClampHoldDurationMs(130.0, 100.0) == 100.0);
	CHECK(core_editorClampHoldDurationMs(150.0, 100.0) == 200.0);
	CHECK(core_editorClampHoldDurationMs(-50.0, 100.0) == 0.0);
	CHECK(core_editorClampHoldDurationMs(-50.0, 0.0) == 0.0);
	CHECK(core_editorClampHoldDurationMs(20000000.0, 100.0) == 16777215.0);
	CHECK(core_editorClampHoldDurationMs(20000000.0, 0.0) == 16777215.0);
	CHECK(core_editorClampHoldDurationMs(16777215.0, 1.0) == 16777215.0);
	CHECK(core_editorClampHoldDurationMs(1234.0, 0.0) == 1234.0);

	// updateHoldFromCursor: snap cursor, subtract note head, clamp + snap.
	CHECK(core_editorHoldDurationFromCursorMs(2500.0, 1000.0, 100.0) == 1500.0);
	CHECK(core_editorHoldDurationFromCursorMs(2510.0, 1000.0, 100.0) == 1500.0);
	CHECK(core_editorHoldDurationFromCursorMs(500.0, 1000.0, 100.0) == 0.0); // inverted -> tap
	CHECK(core_editorHoldDurationFromCursorMs(1250.0, 0.0, 100.0) == 1300.0);
	CHECK(core_editorHoldDurationFromCursorMs(130.0, 50.0, 100.0) == 100.0);
}

// ---------------------------------------------------------------------------
// Chart loop through the FVC7 save/load path + note tool operations
// ---------------------------------------------------------------------------
struct Rec {
	double pos = 0.0, dur = 0.0;
	int32_t idx = 0, type = 0, lane = 0;
	bool operator==(const Rec& o) const {
		return pos == o.pos && dur == o.dur && idx == o.idx && type == o.type && lane == o.lane;
	}
};
static bool readRec(int64_t id, Rec& out) {
	double p = 0.0, d = 0.0;
	uint64_t k = 0;
	if (!core_getNoteFields(id, p, d, k)) return false;
	out.pos = p; out.dur = d;
	out.idx = (int32_t)(k >> 32);
	out.type = (int32_t)((k >> 8) & 0xFFFFFFu);
	out.lane = (int32_t)(k & 0xFFu);
	return true;
}
static std::vector<Rec> readAll() {
	std::vector<Rec> out;
	const int64_t n = core_getLength();
	out.reserve((size_t)(n > 0 ? n : 0));
	for (int64_t i = 0; i < n; ++i) {
		Rec r;
		if (!readRec(i, r)) { CHECK(!"readRec failed"); break; }
		out.push_back(r);
	}
	return out;
}
static std::vector<uint8_t> readFileBytes(const std::string& path) {
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in) return {};
	const std::streamsize n = in.tellg();
	in.seekg(0, std::ios::beg);
	std::vector<uint8_t> b((size_t)n);
	in.read(reinterpret_cast<char*>(b.data()), n);
	return b;
}

static void testChartLoopAndNoteTools() {
	namespace fs = std::filesystem;
	const fs::path tmpPath = fs::temp_directory_path() / "fvc7_sendoff_note_tools.fvc";
	const std::string path = tmpPath.string();
	std::error_code ec;
	fs::remove(tmpPath, ec);

	// Seed notes through the FVC7 file container (the format's only source).
	std::vector<fvc7::Note> seed;
	seed.push_back(mk(0.125, 0.0, 0, 0, 0));
	seed.push_back(mk(0.25, 0.5, 1, 1, 1));
	seed.push_back(mk(0.25, 0.0, 2, 0, 0));
	seed.push_back(mk(1.5, 0.0, 1, 0, 0));
	std::vector<uint8_t> bytes;
	CHECK(fvc7::encodeFile(seed, bytes));
	{
		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		out.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize)bytes.size());
	}
	core_loadChart(path.c_str());
	CHECK(core_getLength() == 4);
	std::vector<Rec> all = readAll();
	CHECK(all.size() == 4);
	CHECK(all[0].pos == 0.125 && all[0].idx == 0 && all[0].lane == 0 && all[0].type == 0);
	CHECK(all[1].pos == 0.25 && all[1].dur == 0.5 && all[1].idx == 1 && all[1].type == 1 && all[1].lane == 1);
	CHECK(all[2].pos == 0.25 && all[2].idx == 2 && all[2].lane == 0);
	CHECK(all[3].pos == 1.5 && all[3].idx == 1 && all[3].lane == 0);

	// getNotePosition (native) and getNoteFields3 scratch path agree.
	for (int64_t i = 0; i < 4; ++i) {
		const int64_t kind = core_getNoteFields3(i); // fills the scratch pos/dur slots
		CHECK(kind == (int64_t)chart_kindOf(packNote(
			all[(size_t)i].pos, all[(size_t)i].dur, (uint32_t)all[(size_t)i].idx,
			(uint32_t)all[(size_t)i].type, (uint32_t)all[(size_t)i].lane)));
		CHECK(core_getNotePosition(i) == all[(size_t)i].pos);
		CHECK(core_getNotePosition(i) == core_getNoteFieldsPos());
		CHECK(core_getNoteFieldsDur() == all[(size_t)i].dur);
	}
	CHECK(core_getNotePosition(99) == 0.0);

	// editorNoteType: the retype pickup read.
	CHECK(core_editorNoteType(0) == 0);
	CHECK(core_editorNoteType(1) == 1);
	CHECK(core_editorNoteType(-1) == -1);
	CHECK(core_editorNoteType(4) == -1);

	// Hold-duration note tool: duration updated at the SAME id, ids unchanged.
	{
		const Rec before = all[1];
		const double newDurMs = core_editorClampHoldDurationMs(750.0, 50.0);
		CHECK(newDurMs == 750.0);
		const double newDurSec = core_msToNoteDuration(newDurMs);
		const int64_t newId = core_editorReplaceNote(1, before.pos, newDurSec, before.idx, before.type, before.lane);
		CHECK(newId == 1);
		CHECK(core_getLength() == 4);
		Rec after;
		CHECK(readRec(1, after));
		CHECK(after.pos == before.pos);
		CHECK(after.dur == 0.75);
		CHECK(after.idx == before.idx && after.type == before.type && after.lane == before.lane);
		Rec later;
		CHECK(readRec(2, later));
		CHECK(later == all[2]);
		CHECK(readRec(3, later));
		CHECK(later == all[3]);
		all = readAll();
	}

	// Retype note tool: type changes, lane/position/duration/index stay put.
	{
		const Rec before = all[0];
		const int64_t newId = core_editorReplaceNote(0, before.pos, before.dur, before.idx, 6, before.lane);
		CHECK(newId == 0);
		CHECK(core_editorNoteType(0) == 6);
		Rec after;
		CHECK(readRec(0, after));
		CHECK(after.type == 6 && after.lane == before.lane && after.idx == before.idx
			&& after.pos == before.pos && after.dur == before.dur);
		CHECK(core_editorReplaceNote(-1, 0.0, 0.0, 0, 0, 0) == -1);
		CHECK(core_editorReplaceNote(99, 0.0, 0.0, 0, 0, 0) == -1);
		all = readAll();
	}

	// Add / remove still work on the FVC7-loaded store.
	const int64_t added = core_addNote(core_msToNotePosition(2000.0), 0.0, 3, 0, 0);
	CHECK(added == 4);
	CHECK(core_getLength() == 5);
	core_removeNote(4);
	CHECK(core_getLength() == 4);

	// Save writes FVC7, uncompressed, and reloads bit-exact.
	CHECK(core_saveChart());
	const std::vector<uint8_t> saved = readFileBytes(path);
	CHECK(saved.size() >= fvc7::kHeaderBytes);
	CHECK(std::memcmp(saved.data(), "FVC7", 4) == 0);
	{
		const uint8_t zstdMagic[4] = { 0x28, 0xB5, 0x2F, 0xFD };
		CHECK(std::search(saved.begin(), saved.end(), zstdMagic, zstdMagic + 4) == saved.end());
	}
	std::vector<fvc7::Note> decoded;
	CHECK(fvc7::decodeFile(saved.data(), saved.size(), decoded));
	CHECK(decoded.size() == 4);
	for (size_t i = 0; i < 4 && i < decoded.size(); ++i) {
		CHECK(decoded[i].pos == all[i].pos);
		CHECK(decoded[i].dur == all[i].dur);
		CHECK((int32_t)decoded[i].idx == all[i].idx);
		CHECK((int32_t)decoded[i].type == all[i].type);
		CHECK((int32_t)decoded[i].lane == all[i].lane);
	}
	core_destroyChart();
	core_loadChart(path.c_str());
	CHECK(core_getLength() == 4);
	const std::vector<Rec> reloaded = readAll();
	for (size_t i = 0; i < reloaded.size() && i < all.size(); ++i) CHECK(reloaded[i] == all[i]);

	// Garbage / truncated files are rejected by the loader.
	{
		const fs::path badPath = fs::temp_directory_path() / "fvc7_sendoff_bad.fvc";
		std::vector<uint8_t> bad = saved;
		bad.resize(bad.size() / 2);
		{
			std::ofstream out(badPath.string(), std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(bad.data()), (std::streamsize)bad.size());
		}
		core_loadChart(badPath.string().c_str());
		CHECK(core_getLength() == 0);
		fs::remove(badPath, ec);
	}
	core_destroyChart();
	fs::remove(tmpPath, ec);
}

// Replace / retype on charts whose shards each hold ONE note. The replaced
// note must stay in its own second's shard and the saved FVC7 file must
// still reload (an old remove+insertAtId replace could move the note into
// the next shard and corrupt the save).
static void testSparseShardReplace() {
	namespace fs = std::filesystem;
	const fs::path tmpPath = fs::temp_directory_path() / "fvc7_sendoff_sparse.fvc";
	const std::string path = tmpPath.string();
	std::error_code ec;
	fs::remove(tmpPath, ec);

	std::vector<fvc7::Note> seed;
	seed.push_back(mk(0.5, 0.0, 1, 0, 0));   // second 0: the only note
	seed.push_back(mk(1.5, 0.25, 2, 3, 1));  // second 1: the only note
	seed.push_back(mk(2.5, 0.0, 0, 0, 0));   // second 2: the only note
	seed.push_back(mk(3.5, 0.0, 1, 0, 0));   // second 3: the only note
	std::vector<uint8_t> bytes;
	CHECK(fvc7::encodeFile(seed, bytes));
	{
		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		out.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize)bytes.size());
	}
	core_loadChart(path.c_str());
	CHECK(core_getLength() == 4);

	// Duration edit on the first note (keep position): same id.
	CHECK(core_editorReplaceNote(0, 0.5, 0.75, 1, 2, 0) == 0);
	// Retype the single note of a middle shard.
	CHECK(core_editorReplaceNote(1, 1.5, 0.25, 2, 5, 1) == 1);
	// Move a note within its own second (still same id).
	CHECK(core_editorReplaceNote(0, 0.75, 0.75, 1, 2, 0) == 0);
	// Replace the last note as well.
	CHECK(core_editorReplaceNote(3, 3.5, 0.5, 1, 0, 0) == 3);
	CHECK(core_getLength() == 4);

	Rec r;
	CHECK(readRec(0, r) && r.pos == 0.75 && r.dur == 0.75 && r.idx == 1 && r.type == 2 && r.lane == 0);
	CHECK(readRec(1, r) && r.pos == 1.5 && r.dur == 0.25 && r.idx == 2 && r.type == 5 && r.lane == 1);
	CHECK(readRec(2, r) && r.pos == 2.5 && r.dur == 0.0 && r.idx == 0 && r.type == 0 && r.lane == 0);
	CHECK(readRec(3, r) && r.pos == 3.5 && r.dur == 0.5 && r.idx == 1 && r.type == 0 && r.lane == 0);

	// Save -> the FVC7 container decodes and reloads cleanly.
	CHECK(core_saveChart());
	const std::vector<uint8_t> saved = readFileBytes(path);
	CHECK(saved.size() >= fvc7::kHeaderBytes && std::memcmp(saved.data(), "FVC7", 4) == 0);
	std::vector<fvc7::Note> decoded;
	CHECK(fvc7::decodeFile(saved.data(), saved.size(), decoded));
	CHECK(decoded.size() == 4);
	if (decoded.size() == 4) {
		CHECK(decoded[0].pos == 0.75 && decoded[0].dur == 0.75 && decoded[0].type == 2);
		CHECK(decoded[1].pos == 1.5 && decoded[1].type == 5 && decoded[1].lane == 1);
		CHECK(decoded[2].pos == 2.5 && decoded[2].type == 0);
		CHECK(decoded[3].pos == 3.5 && decoded[3].dur == 0.5);
	}
	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	CHECK(fvc7::parseFile(saved.data(), saved.size(), shardCount, totalNotes));
	CHECK(shardCount == 4 && totalNotes == 4);
	core_destroyChart();
	core_loadChart(path.c_str());
	CHECK(core_getLength() == 4);
	CHECK(readRec(0, r) && r.pos == 0.75 && r.dur == 0.75 && r.type == 2);
	CHECK(readRec(1, r) && r.pos == 1.5 && r.dur == 0.25 && r.type == 5);
	CHECK(readRec(3, r) && r.pos == 3.5 && r.dur == 0.5);
	core_destroyChart();
	fs::remove(tmpPath, ec);
}

int main() {
	setvbuf(stdout, nullptr, _IONBF, 0);
	testKindPacking();
	testTimeConversions();
	testHoldMath();
	testChartLoopAndNoteTools();
	testSparseShardReplace();
	std::printf("test_note_tools: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
