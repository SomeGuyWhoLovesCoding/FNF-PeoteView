// Chart extern note-field and note-tool tests.
//
// These are the C++ conversions of the Haxe lines removed from MetaNote.hx,
// MetaNoteCmd.hx, EditorEditSystem.hx and StrumlineNoteInteraction.hx:
//   * MetaNote kind packing / unpacking (including the default lane route);
//   * MetaNote / MetaNoteCmd field decoding and same-note comparison;
//   * ms <-> seconds note-position and note-duration conversions;
//   * editor snap / hold-duration clamp / hold-from-cursor math;
//   * editorReplaceNote and editorNoteType note-tool operations;
//   * the whole chart loop through the FVC8 save/load path (pure float64
//     note elements [position (sign bit = duration)][duration] + shard increment markers);
//   * the native editor note tool moved out of EditorEditSystem.hx:
//     selection ranges, undo/redo history, add/remove/replace, copy/cut/paste,
//     mirror, shift, delete-selection, hold-duration and retype.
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

static fvc8::Note mk(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
	fvc8::Note n;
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
	CHECK(core_editorHoldDurationFromCursorMs(500.0, 1000.0, 100.0) == 0.0); // inverted -> no duration
	CHECK(core_editorHoldDurationFromCursorMs(1250.0, 0.0, 100.0) == 1300.0);
	CHECK(core_editorHoldDurationFromCursorMs(130.0, 50.0, 100.0) == 100.0);
}

// ---------------------------------------------------------------------------
// Chart loop through the FVC8 save/load path + note tool operations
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
	const fs::path tmpPath = fs::temp_directory_path() / "fvc8_sendoff_note_tools.fvc";
	const std::string path = tmpPath.string();
	std::error_code ec;
	fs::remove(tmpPath, ec);

	// Seed notes through the FVC8 file container (the format's only source).
	std::vector<fvc8::Note> seed;
	seed.push_back(mk(0.125, 0.0, 0, 0, 0));
	seed.push_back(mk(0.25, 0.5, 1, 1, 1));
	seed.push_back(mk(0.25, 0.0, 2, 0, 0));
	seed.push_back(mk(1.5, 0.0, 1, 0, 0));
	std::vector<uint8_t> bytes;
	CHECK(fvc8::encodeFile(seed, bytes));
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

	// Add / remove still work on the FVC8-loaded store.
	const int64_t added = core_addNote(core_msToNotePosition(2000.0), 0.0, 3, 0, 0);
	CHECK(added == 4);
	CHECK(core_getLength() == 5);
	core_removeNote(4);
	CHECK(core_getLength() == 4);

	// Save writes FVC8, uncompressed, and reloads bit-exact.
	CHECK(core_saveChart());
	const std::vector<uint8_t> saved = readFileBytes(path);
	CHECK(saved.size() >= fvc8::kHeaderBytes);
	CHECK(std::memcmp(saved.data(), "FVC8", 4) == 0);
	{
		const uint8_t zstdMagic[4] = { 0x28, 0xB5, 0x2F, 0xFD };
		CHECK(std::search(saved.begin(), saved.end(), zstdMagic, zstdMagic + 4) == saved.end());
	}
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(saved.data(), saved.size(), decoded));
	CHECK(decoded.size() == 4);
	// The FVC8 stream stores each shard in increment-sweep order; the stable
	// position sort is what the loader applies, and it restores the live order.
	std::stable_sort(decoded.begin(), decoded.end(), [](const fvc8::Note& a, const fvc8::Note& b) { return a.pos < b.pos; });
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
		const fs::path badPath = fs::temp_directory_path() / "fvc8_sendoff_bad.fvc";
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

// Replace / retype on sparse charts (one note per second). The replaced
// note must keep its id and slot, and the saved FVC8 file must still reload
// (the loader re-splits the decoded notes into per-second in-memory shards).
static void testSparseShardReplace() {
	namespace fs = std::filesystem;
	const fs::path tmpPath = fs::temp_directory_path() / "fvc8_sendoff_sparse.fvc";
	const std::string path = tmpPath.string();
	std::error_code ec;
	fs::remove(tmpPath, ec);

	std::vector<fvc8::Note> seed;
	seed.push_back(mk(0.5, 0.0, 1, 0, 0));   // second 0: the only note
	seed.push_back(mk(1.5, 0.25, 2, 3, 1));  // second 1: the only note
	seed.push_back(mk(2.5, 0.0, 0, 0, 0));   // second 2: the only note
	seed.push_back(mk(3.5, 0.0, 1, 0, 0));   // second 3: the only note
	std::vector<uint8_t> bytes;
	CHECK(fvc8::encodeFile(seed, bytes));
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

	// Save -> the FVC8 container decodes and reloads cleanly. The shard is in
	// increment-sweep order; the stable position sort restores the note order.
	CHECK(core_saveChart());
	const std::vector<uint8_t> saved = readFileBytes(path);
	CHECK(saved.size() >= fvc8::kHeaderBytes && std::memcmp(saved.data(), "FVC8", 4) == 0);
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(saved.data(), saved.size(), decoded));
	std::stable_sort(decoded.begin(), decoded.end(), [](const fvc8::Note& a, const fvc8::Note& b) { return a.pos < b.pos; });
	CHECK(decoded.size() == 4);
	if (decoded.size() == 4) {
		CHECK(decoded[0].pos == 0.75 && decoded[0].dur == 0.75 && decoded[0].type == 2);
		CHECK(decoded[1].pos == 1.5 && decoded[1].type == 5 && decoded[1].lane == 1);
		CHECK(decoded[2].pos == 2.5 && decoded[2].type == 0);
		CHECK(decoded[3].pos == 3.5 && decoded[3].dur == 0.5);
	}
	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	CHECK(fvc8::parseFile(saved.data(), saved.size(), shardCount, totalNotes));
	CHECK(shardCount == 1 && totalNotes == 4);
	core_destroyChart();
	core_loadChart(path.c_str());
	CHECK(core_getLength() == 4);
	CHECK(readRec(0, r) && r.pos == 0.75 && r.dur == 0.75 && r.type == 2);
	CHECK(readRec(1, r) && r.pos == 1.5 && r.dur == 0.25 && r.type == 5);
	CHECK(readRec(3, r) && r.pos == 3.5 && r.dur == 0.5);
	core_destroyChart();
	fs::remove(tmpPath, ec);
}

// ---------------------------------------------------------------------------
// Native chart-editor note tool (EditorEditSystem.hx moved into the extern):
// selection ranges, undo/redo, add/remove/replace, copy/cut/paste, mirror,
// shift, delete-selection, hold-duration and retype.
// ---------------------------------------------------------------------------
static bool selectionIs(int64_t a, int64_t b) {
	return core_editorSelectionRangeCount() == 1 && core_editorSelectionRangeLo(0) == a && core_editorSelectionRangeHi(0) == b;
}

static void loadSeedChart(const std::string& path, const std::vector<fvc8::Note>& seed) {
	// Flush (and drop) any queued autosave of the previous chart first,
	// otherwise the drain inside core_loadChart would overwrite the seed
	// bytes written just below with the old chart.
	core_destroyChart();
	std::vector<uint8_t> bytes;
	CHECK(fvc8::encodeFile(seed, bytes));
	{
		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		out.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize)bytes.size());
	}
	core_loadChart(path.c_str());
}

static void testNativeEditorTool() {
	namespace fs = std::filesystem;
	const fs::path tmpPath = fs::temp_directory_path() / "fvc8_sendoff_editor_tool.fvc";
	const std::string path = tmpPath.string();
	std::error_code ec;
	fs::remove(tmpPath, ec);

	std::vector<fvc8::Note> seed;
	seed.push_back(mk(0.125, 0.0, 0, 0, 0)); // A id 0
	seed.push_back(mk(0.25, 0.5, 1, 1, 1));  // B id 1
	seed.push_back(mk(0.25, 0.0, 2, 0, 0));  // C id 2
	seed.push_back(mk(1.5, 0.0, 1, 0, 0));   // D id 3
	loadSeedChart(path, seed);
	CHECK(core_getLength() == 4);

	// ---- selection basics ----
	CHECK(!core_editorHasSelection());
	CHECK(core_editorSelectionSize() == 0);
	core_editorSelectAll();
	CHECK(core_editorHasSelection() && selectionIs(0, 3));
	CHECK(core_editorSelectionSize() == 4);
	core_editorClearSelection();
	CHECK(!core_editorHasSelection());

	CHECK(core_editorToggleSelected(2) == true);
	CHECK(core_editorIsSelected(2));
	CHECK(core_editorToggleSelected(1) == true);
	CHECK(core_editorToggleSelected(3) == true);
	CHECK(selectionIs(1, 3));
	CHECK(core_editorSelectionSize() == 3);
	// Toggling the middle id out splits the span into two.
	CHECK(core_editorToggleSelected(2) == false);
	CHECK(core_editorSelectionRangeCount() == 2);
	CHECK(core_editorSelectionRangeLo(0) == 1 && core_editorSelectionRangeHi(0) == 1);
	CHECK(core_editorSelectionRangeLo(1) == 3 && core_editorSelectionRangeHi(1) == 3);
	CHECK(core_editorToggleSelected(99) == false); // invalid id
	CHECK(core_editorToggleSelected(-1) == false);

	// Staged selection: replace, then union-add.
	core_editorClearSelectionStage();
	core_editorStageSelectionRange(0, 0);
	core_editorStageSelectionRange(2, 2);
	core_editorSelectStaged();
	CHECK(core_editorSelectionRangeCount() == 2);
	CHECK(core_editorIsSelected(0) && core_editorIsSelected(2));
	core_editorStageSelectionRange(1, 1);
	core_editorAddStagedToSelection();
	CHECK(selectionIs(0, 2));
	CHECK(core_editorSelectionSize() == 3);
	// Staging an out-of-range range is clamped/dropped natively.
	core_editorStageSelectionRange(50, 60);
	core_editorStageSelectionRange(-5, 0);
	core_editorSelectStaged();
	CHECK(selectionIs(0, 0));

	// ---- add with undo/redo and selection remap ----
	core_editorSelectAll();
	const int64_t added = core_editorAdd(2.0, 0.0, 3, 0, 0);
	CHECK(added == 4);
	CHECK(core_getLength() == 5);
	CHECK(core_editorCanUndo() && !core_editorCanRedo());
	// Inserting at id 4 does not move ids 0..3: selection stays 0..3.
	CHECK(selectionIs(0, 3));
	// A new note at 0.125 lands before the existing tie -> id 0, everything
	// after it shifts up by one, and the selection remaps with it.
	core_editorClearSelection();
	core_editorStageSelectionRange(2, 2);
	core_editorSelectStaged();
	const int64_t head = core_editorAdd(0.125, 0.0, 0, 0, 0);
	CHECK(head == 0);
	CHECK(core_getLength() == 6);
	CHECK(core_editorIsSelected(3) && !core_editorIsSelected(2));
	Rec r;
	CHECK(readRec(0, r) && r.pos == 0.125 && r.idx == 0 && r.type == 0 && r.lane == 0);
	CHECK(readRec(1, r) && r.pos == 0.125 && r.dur == 0.0); // old A shifted to id 1
	// Undo removes exactly the added id 0 and remaps the selection back.
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 5);
	CHECK(core_editorIsSelected(2) && !core_editorIsSelected(3));
	CHECK(readRec(0, r) && r.pos == 0.125 && r.idx == 0);
	CHECK(core_editorCanRedo());
	// Redo re-inserts at the SAME id 0 and selects it.
	CHECK(core_editorRedo());
	CHECK(core_getLength() == 6);
	CHECK(selectionIs(0, 0));
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 5);

	// ---- remove with undo/redo ----
	core_editorClearSelection();
	core_editorStageSelectionRange(1, 2);
	core_editorSelectStaged();
	CHECK(core_editorRemove(4)); // the 2.0s note
	CHECK(core_getLength() == 4);
	CHECK(selectionIs(1, 2));
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 5);
	CHECK(selectionIs(4, 4)); // the restored note is selected at its exact id
	CHECK(readRec(4, r) && r.pos == 2.0);
	CHECK(core_editorRedo());
	CHECK(core_getLength() == 4);
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 5);
	CHECK(core_editorRemove(-1) == false);
	CHECK(core_editorRemove(99) == false);

	// ---- batch remove by ids is ONE undo command ----
	{
		core_editorClearSelectionStage();
		core_editorStageSelectionRange(3, 3);
		core_editorStageSelectionRange(4, 4);
		CHECK(core_editorRemoveStagedRanges() == 2);
		CHECK(core_getLength() == 3);
		CHECK(core_editorUndo());
		CHECK(core_getLength() == 5);
		// Snapshot replay restores the notes and selects them.
		CHECK(core_editorSelectionSize() == 2);
		CHECK(readRec(3, r) && r.pos == 1.5);
		CHECK(readRec(4, r) && r.pos == 2.0);
		CHECK(core_editorRedo());
		CHECK(core_getLength() == 3);
		CHECK(core_editorUndo());
		CHECK(core_getLength() == 5);
	}

	// ---- held-duration + retype note tools (one recorded replace each) ----
	const int64_t holdId = core_editorSetHoldDurationMs(1, 750.0, 50.0);
	CHECK(holdId == 1);
	CHECK(readRec(1, r) && r.dur == 0.75 && r.type == 1 && r.lane == 1);
	CHECK(core_editorUndo());
	CHECK(readRec(1, r) && r.dur == 0.5);
	CHECK(core_editorRedo());
	CHECK(readRec(1, r) && r.dur == 0.75);
	// Same duration: no change, no error, id unchanged.
	CHECK(core_editorSetHoldDurationMs(1, 750.0, 50.0) == 1);
	// Clamps negative to no duration and drops the duration field.
	CHECK(core_editorSetHoldDurationMs(1, -100.0, 50.0) == 1);
	CHECK(readRec(1, r) && r.dur == 0.0);
	CHECK(core_editorUndo());
	CHECK(readRec(1, r) && r.dur == 0.75);
	const int64_t retyped = core_editorRetypeHeld(1, 7);
	CHECK(retyped == 1);
	CHECK(readRec(1, r) && r.type == 7 && r.dur == 0.75 && r.lane == 1 && r.idx == 1);
	CHECK(core_editorRetypeHeld(1, 7) == 1); // same type: no-op
	CHECK(core_editorUndo());
	CHECK(readRec(1, r) && r.type == 1);
	CHECK(core_editorRedo());
	CHECK(readRec(1, r) && r.type == 7);
	CHECK(core_editorSetHoldDurationMs(-1, 100.0, 50.0) == -1);
	CHECK(core_editorSetHoldDurationMs(99, 100.0, 50.0) == -1);
	CHECK(core_editorRetypeHeld(-1, 3) == -1);
	CHECK(core_editorRetypeHeld(99, 3) == -1);

	// ---- recorded replace / findNoteByData ----
	CHECK(core_editorFindNoteByData(0.125, 0.0, 0, 0, 0) == 0);
	CHECK(core_editorFindNoteByData(0.25, 0.0, 2, 0, 0) == 2);
	CHECK(core_editorFindNoteByData(0.125, 0.5, 0, 0, 0) == -1);
	{
		const Rec a = [&] { Rec t; readRec(0, t); return t; }();
		CHECK(core_editorReplace(0, a.pos, 0.5, a.idx, a.type, a.lane) == 0);
		CHECK(readRec(0, r) && r.dur == 0.5);
		CHECK(core_editorUndo());
		CHECK(readRec(0, r) && r.dur == 0.0);
		CHECK(core_editorRedo());
		CHECK(readRec(0, r) && r.dur == 0.5);
		CHECK(core_editorReplace(-1, 0.0, 0.0, 0, 0, 0) == -1);
		CHECK(core_editorReplace(99, 0.0, 0.0, 0, 0, 0) == -1);
	}
	CHECK(core_noteFieldsEqual(1.0, 0.5, core_packNoteKind(3, 4, 1), 1.0, 0.5, core_packNoteKind(3, 4, 1)));
	CHECK(!core_noteFieldsEqual(1.0, 0.5, core_packNoteKind(3, 4, 1), 1.0, 0.5, core_packNoteKind(3, 4, 0)));
	CHECK(!core_noteFieldsEqual(1.0, 0.5, core_packNoteKind(3, 4, 1), 1.0, 0.25, core_packNoteKind(3, 4, 1)));
	CHECK(!core_noteFieldsEqual(1.0, 0.5, core_packNoteKind(3, 4, 1), 2.0, 0.5, core_packNoteKind(3, 4, 1)));

	// ---- delete-selection / undo / redo ----
	core_destroyChart();
	loadSeedChart(path, seed);
	core_editorSelectAll();
	CHECK(core_editorDeleteSelection());
	CHECK(core_getLength() == 0);
	CHECK(!core_editorHasSelection());
	CHECK(!core_editorDeleteSelection()); // empty selection is a no-op
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 4);
	CHECK(selectionIs(0, 3)); // snapshot replay selects the restored notes
	CHECK(core_editorRedo());
	CHECK(core_getLength() == 0);
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 4);

	// ---- copy / cut / paste ----
	core_editorClearSelection();
	core_editorStageSelectionRange(1, 2); // B (0.25,0.5,idx1,type1,lane1) + C (0.25,0,idx2,type0,lane0)
	core_editorSelectStaged();
	CHECK(core_editorCopy());
	CHECK(core_clipboardHas() && core_clipboardCount() == 2);
	// Paste at anchor 3.0 from origin (0,0), mania 4, 2 strumlines.
	CHECK(core_editorPaste(3.0, 0, 0, 4, 2));
	CHECK(core_getLength() == 6);
	// The pasted notes are selected (their added ranges).
	CHECK(core_editorSelectionSize() == 2);
	CHECK(readRec(4, r) && r.pos == 3.0 && r.dur == 0.5 && r.idx == 0 && r.lane == 0);
	CHECK(readRec(5, r) && r.pos == 3.0 && r.dur == 0.0 && r.idx == 1 && r.lane == 1);
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 4);
	CHECK(core_editorRedo());
	CHECK(core_getLength() == 6);
	CHECK(readRec(4, r) && r.pos == 3.0 && r.idx == 0);
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 4);

	// Cut the selection: copy + delete = one undo entry restoring + selecting it.
	core_editorClearSelection();
	core_editorStageSelectionRange(0, 0);
	core_editorSelectStaged();
	CHECK(core_editorCut());
	CHECK(core_getLength() == 3);
	CHECK(!core_editorHasSelection());
	CHECK(core_clipboardCount() == 1);
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 4);
	CHECK(selectionIs(0, 0));
	CHECK(readRec(0, r) && r.pos == 0.125);

	// ---- mirror (involutive undo) + shift (inverse delta undo) ----
	core_destroyChart();
	loadSeedChart(path, seed);
	core_editorClearSelection();
	core_editorStageSelectionRange(1, 3); // B idx1, C idx2, D idx1
	core_editorSelectStaged();
	CHECK(core_editorMirrorSelection());
	CHECK(readRec(1, r) && r.idx == 2);
	CHECK(readRec(2, r) && r.idx == 1);
	CHECK(readRec(3, r) && r.idx == 2);
	CHECK(selectionIs(1, 3)); // ids never move
	CHECK(core_editorUndo());
	CHECK(readRec(1, r) && r.idx == 1);
	CHECK(readRec(2, r) && r.idx == 2);
	CHECK(readRec(3, r) && r.idx == 1);
	CHECK(core_editorRedo());
	CHECK(readRec(1, r) && r.idx == 2 && readRec(2, r) && r.idx == 1);
	CHECK(core_editorUndo());
	// Shift columns +1 (mod 4) and lanes -1 (mod 2).
	CHECK(core_editorShiftSelection(1, -1, 4, 2));
	CHECK(readRec(1, r) && r.idx == 2 && r.lane == 0);
	CHECK(readRec(2, r) && r.idx == 3 && r.lane == 1);
	CHECK(readRec(3, r) && r.idx == 2 && r.lane == 1);
	CHECK(selectionIs(1, 3));
	CHECK(core_editorUndo());
	CHECK(readRec(1, r) && r.idx == 1 && r.lane == 1);
	CHECK(readRec(2, r) && r.idx == 2 && r.lane == 0);
	CHECK(readRec(3, r) && r.idx == 1 && r.lane == 0);
	CHECK(core_editorRedo());
	CHECK(readRec(1, r) && r.idx == 2 && r.lane == 0);
	CHECK(core_editorUndo());
	CHECK(!core_editorShiftSelection(0, 0, 4, 2));
	CHECK(selectionIs(1, 3));

	// ---- history is per chart; a fresh load starts clean ----
	core_destroyChart();
	loadSeedChart(path, seed);
	CHECK(!core_editorCanUndo() && !core_editorCanRedo());
	CHECK(!core_editorHasSelection());
	CHECK(core_editorUndo() == false);
	CHECK(core_editorRedo() == false);

	core_destroyChart();
	fs::remove(tmpPath, ec);
}

// ---------------------------------------------------------------------------
// Deep editor tests: selection, undo/redo, mirror, lane moving, index moving.
// run_tests.bat builds and runs this file twice: once with the SSE2 range
// kernels and once with /DFVC_EDIT_NO_SSE2 (the scalar path); both must pass
// the same checks.
// ---------------------------------------------------------------------------
static bool recsEq(const std::vector<Rec>& a, const std::vector<Rec>& b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (!(a[i] == b[i])) return false;
	return true;
}
static int64_t selCountOf(const std::vector<bool>& sel) {
	int64_t n = 0;
	for (bool b : sel) if (b) ++n;
	return n;
}
// Sorted, non-empty, non-touching spans whose widths sum to selectionSize,
// plus -1 for every out-of-bounds range read.
static void checkSelectionInvariants() {
	const int32_t rc = core_editorSelectionRangeCount();
	int64_t prevHi = -2, total = 0;
	bool ok = true;
	for (int32_t k = 0; k < rc; ++k) {
		const int64_t lo = core_editorSelectionRangeLo(k);
		const int64_t hi = core_editorSelectionRangeHi(k);
		if (lo < 0 || lo > hi || lo <= prevHi + 1) ok = false;
		prevHi = hi;
		total += hi - lo + 1;
	}
	CHECK(ok);
	CHECK(total == core_editorSelectionSize());
	CHECK(core_editorIsSelected(-1) == false && core_editorIsSelected(core_getLength()) == false);
	CHECK(core_editorSelectionRangeLo(-1) == -1 && core_editorSelectionRangeHi(-1) == -1);
	CHECK(core_editorSelectionRangeLo(rc) == -1 && core_editorSelectionRangeHi(rc) == -1);
}

static void testEditorSelectionDeep() {
	namespace fs = std::filesystem;
	const fs::path tmpPath = fs::temp_directory_path() / "fvc8_sendoff_editor_sel.fvc";
	const std::string path = tmpPath.string();
	std::error_code ec;
	fs::remove(tmpPath, ec);

	std::vector<fvc8::Note> seed;
	for (int i = 0; i < 48; ++i)
		seed.push_back(mk(0.25 * i, (i % 5 == 0) ? 0.125 : 0.0,
			(uint32_t)(i % 4), (uint32_t)(i % 3), (uint32_t)(i % 2)));
	loadSeedChart(path, seed);
	CHECK(core_getLength() == 48);

	// Toggle stress against a boolean reference model (deterministic LCG).
	core_editorClearSelection();
	std::vector<bool> ref(48, false);
	uint32_t rng = 0x12345678u;
	auto nextRng = [&]() { rng = rng * 1664525u + 1013904223u; return rng; };
	bool modelOk = true;
	for (int step = 0; step < 300 && modelOk; ++step) {
		const bool invalid = (nextRng() % 20u == 0u);
		const int id = invalid ? (int)(nextRng() % 4u) + 100 : (int)(nextRng() % 48u);
		const bool expectNew = !invalid ? !ref[(size_t)id] : false;
		const bool got = core_editorToggleSelected(id);
		if (got != expectNew) { modelOk = false; break; }
		if (!invalid) ref[(size_t)id] = got;
		if (core_editorSelectionSize() != selCountOf(ref)) { modelOk = false; break; }
		for (int i = 0; i < 48; ++i)
			if (core_editorIsSelected(i) != ref[(size_t)i]) { modelOk = false; break; }
		if (!modelOk) break;
		const int32_t rc = core_editorSelectionRangeCount();
		int64_t prevHi = -2;
		for (int32_t k = 0; k < rc; ++k) {
			const int64_t lo = core_editorSelectionRangeLo(k);
			const int64_t hi = core_editorSelectionRangeHi(k);
			if (lo < 0 || lo > hi || lo <= prevHi + 1) modelOk = false;
			prevHi = hi;
		}
	}
	CHECK(modelOk);
	core_editorToggleSelected(48);
	core_editorToggleSelected(-3);
	for (int i = 0; i < 48; ++i)
		if (core_editorIsSelected(i)) core_editorToggleSelected(i);
	CHECK(!core_editorHasSelection() && core_editorSelectionSize() == 0);
	CHECK(core_editorSelectionRangeCount() == 0);
	checkSelectionInvariants();

	// Staged ranges: unsorted, overlapping, touching, clamped, dropped.
	core_editorClearSelectionStage();
	core_editorStageSelectionRange(10, 12);
	core_editorStageSelectionRange(0, 2);
	core_editorStageSelectionRange(11, 15);   // overlaps 10..12 -> 10..15
	core_editorStageSelectionRange(3, 4);     // touches 0..2 -> 0..4
	core_editorStageSelectionRange(20, 20);
	core_editorStageSelectionRange(19, 19);   // touches 20 -> 19..20
	core_editorStageSelectionRange(-5, 1);    // clamps to 0..1 (inside 0..4)
	core_editorStageSelectionRange(47, 99);   // clamps to 47..47
	core_editorStageSelectionRange(60, 70);   // out of range -> dropped
	core_editorStageSelectionRange(5, 5);     // fills 0..4 + 5 -> 0..5
	core_editorSelectStaged();
	CHECK(core_editorSelectionRangeCount() == 4);
	CHECK(core_editorSelectionRangeLo(0) == 0 && core_editorSelectionRangeHi(0) == 5);
	CHECK(core_editorSelectionRangeLo(1) == 10 && core_editorSelectionRangeHi(1) == 15);
	CHECK(core_editorSelectionRangeLo(2) == 19 && core_editorSelectionRangeHi(2) == 20);
	CHECK(core_editorSelectionRangeLo(3) == 47 && core_editorSelectionRangeHi(3) == 47);
	CHECK(core_editorSelectionSize() == 6 + 6 + 2 + 1);
	checkSelectionInvariants();
	// The stage is consumed by selectStaged (re-committing it empties).
	core_editorSelectStaged();
	CHECK(core_editorSelectionRangeCount() == 0);
	// Reversed stage bounds are ignored.
	core_editorClearSelection();
	core_editorStageSelectionRange(9, 3);
	core_editorSelectStaged();
	CHECK(!core_editorHasSelection());

	// Union-add: incoming ranges merge with the existing spans.
	core_editorClearSelection();
	core_editorStageSelectionRange(0, 3);
	core_editorStageSelectionRange(8, 10);
	core_editorSelectStaged();
	core_editorStageSelectionRange(2, 5);    // fuses 0..3 + 2..5 -> 0..5
	core_editorStageSelectionRange(6, 7);    // touches 5 and 8 -> 0..10
	core_editorStageSelectionRange(15, 16);
	core_editorAddStagedToSelection();
	CHECK(core_editorSelectionRangeCount() == 2);
	CHECK(core_editorSelectionRangeLo(0) == 0 && core_editorSelectionRangeHi(0) == 10);
	CHECK(core_editorSelectionRangeLo(1) == 15 && core_editorSelectionRangeHi(1) == 16);
	CHECK(core_editorSelectionSize() == 13);
	checkSelectionInvariants();
	// Empty / out-of-range stage only: union is a no-op.
	core_editorStageSelectionRange(80, 90);
	core_editorAddStagedToSelection();
	CHECK(core_editorSelectionRangeCount() == 2 && core_editorSelectionSize() == 13);
	// selectStaged with an out-of-range stage drops the selection.
	core_editorStageSelectionRange(80, 90);
	core_editorSelectStaged();
	CHECK(!core_editorHasSelection());
	// Adding an empty stage keeps the selection as it was.
	core_editorSelectAll();
	core_editorClearSelectionStage();
	core_editorAddStagedToSelection();
	CHECK(selectionIs(0, 47));
	checkSelectionInvariants();
	core_editorClearSelection();
	CHECK(!core_editorIsSelected(0) && !core_editorIsSelected(47));
	checkSelectionInvariants();

	core_destroyChart();
	fs::remove(tmpPath, ec);
}

static void testEditorRemapAndHistoryDeep() {
	namespace fs = std::filesystem;
	const fs::path tmpPath = fs::temp_directory_path() / "fvc8_sendoff_editor_remap.fvc";
	const std::string path = tmpPath.string();
	std::error_code ec;
	fs::remove(tmpPath, ec);

	std::vector<fvc8::Note> seed;
	for (int i = 0; i < 12; ++i)
		seed.push_back(mk(0.25 * i, 0.0, (uint32_t)(i % 4), 0, (uint32_t)(i % 2)));

	// ---- selection remap around a removed span ----
	loadSeedChart(path, seed);
	CHECK(core_getLength() == 12);
	core_editorClearSelection();
	core_editorStageSelectionRange(5, 8);
	core_editorSelectStaged();
	core_editorClearSelectionStage();
	core_editorStageSelectionRange(3, 6);
	CHECK(core_editorRemoveStagedRanges() == 4);
	CHECK(core_getLength() == 8);
	CHECK(selectionIs(3, 4)); // old 5,6 removed; old 7,8 land at 3,4
	checkSelectionInvariants();
	Rec r;
	CHECK(readRec(3, r) && r.pos == 1.75 && r.idx == 3);
	CHECK(readRec(4, r) && r.pos == 2.0 && r.idx == 0);
	// Undo restores the notes at their exact ids and selects them.
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 12);
	CHECK(selectionIs(3, 6));
	CHECK(readRec(3, r) && r.pos == 0.75);
	CHECK(readRec(6, r) && r.pos == 1.5);
	// Redo removes [3..6] again; the selected [3..6] is fully removed.
	CHECK(core_editorRedo());
	CHECK(core_getLength() == 8);
	CHECK(!core_editorHasSelection());
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 12);

	// Selection [5..8], remove [6..9]: only old id 5 survives -> [5..5].
	core_editorClearSelection();
	core_editorStageSelectionRange(5, 8);
	core_editorSelectStaged();
	core_editorStageSelectionRange(6, 9);
	CHECK(core_editorRemoveStagedRanges() == 4);
	CHECK(selectionIs(5, 5));
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 12);

	// Two separated spans removed as ONE command: [0,1] and [10,11] while
	// [5..8] is selected -> everything above [0,1] shifts down by 2 -> [3..6].
	core_editorClearSelection();
	core_editorStageSelectionRange(5, 8);
	core_editorSelectStaged();
	core_editorClearSelectionStage();
	core_editorStageSelectionRange(0, 1);
	core_editorStageSelectionRange(10, 11);
	CHECK(core_editorRemoveStagedRanges() == 4);
	CHECK(core_getLength() == 8);
	CHECK(selectionIs(3, 6));
	CHECK(readRec(3, r) && r.pos == 1.25);
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 12);
	// Undo selects the restored ranges [0,1] and [10,11].
	CHECK(core_editorSelectionRangeCount() == 2 && core_editorSelectionSize() == 4);
	CHECK(core_editorIsSelected(0) && core_editorIsSelected(1));
	CHECK(core_editorIsSelected(10) && core_editorIsSelected(11));
	CHECK(core_editorRedo());
	CHECK(core_getLength() == 8 && !core_editorHasSelection());
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 12);

	// ---- selection remap around inserts ----
	// Insert inside the selected span [5..8]: the new note lands at id 6 and
	// the selected span expands with the shift -> [5..9].
	core_editorClearSelection();
	core_editorStageSelectionRange(5, 8);
	core_editorSelectStaged();
	CHECK(core_editorAdd(1.375, 0.0, 2, 1, 1) == 6);
	CHECK(core_getLength() == 13);
	CHECK(selectionIs(5, 9));
	CHECK(readRec(6, r) && r.pos == 1.375 && r.idx == 2 && r.type == 1 && r.lane == 1);
	CHECK(readRec(5, r) && r.pos == 1.25);
	CHECK(readRec(7, r) && r.pos == 1.5);
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 12);
	CHECK(selectionIs(5, 8));
	CHECK(core_editorRedo());
	CHECK(core_getLength() == 13);
	CHECK(selectionIs(6, 6)); // redo selects the re-inserted note
	CHECK(readRec(6, r) && r.pos == 1.375);
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 12);
	// Insert before the selected span [5..8] near the head (after the 0.0
	// note): it lands at id 1 and everything from id 1 on shifts +1.
	core_editorClearSelection();
	core_editorStageSelectionRange(5, 8);
	core_editorSelectStaged();
	CHECK(core_editorAdd(0.001, 0.0, 0, 0, 0) == 1);
	CHECK(core_getLength() == 13);
	CHECK(readRec(0, r) && r.pos == 0.0);
	CHECK(readRec(1, r) && r.pos == 0.001);
	CHECK(readRec(6, r) && r.pos == 1.25); // old id 5
	CHECK(selectionIs(6, 9));
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 12);
	CHECK(selectionIs(5, 8));
	// Insert after the selected span: selection unchanged.
	core_editorAdd(5.5, 0.0, 0, 0, 0);
	CHECK(selectionIs(5, 8));
	CHECK(core_editorUndo());

	// ---- replace: same id, crossing positions, across a second ----
	loadSeedChart(path, seed);
	core_editorSelectAll();
	// Move id 1 (pos 0.25) to 0.6: it lands between the old id 2 and id 3.
	CHECK(core_editorReplace(1, 0.6, 0.0, 9, 3, 1) == 2);
	CHECK(core_getLength() == 12);
	CHECK(readRec(0, r) && r.pos == 0.0);
	CHECK(readRec(1, r) && r.pos == 0.5);
	CHECK(readRec(2, r) && r.pos == 0.6 && r.idx == 9 && r.type == 3 && r.lane == 1);
	CHECK(readRec(3, r) && r.pos == 0.75);
	CHECK(core_editorIsSelected(2));
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 12);
	CHECK(readRec(0, r) && r.pos == 0.0);
	CHECK(readRec(1, r) && r.pos == 0.25 && r.idx == 1 && r.type == 0 && r.lane == 1);
	CHECK(readRec(2, r) && r.pos == 0.5);
	CHECK(readRec(3, r) && r.pos == 0.75);
	CHECK(selectionIs(0, 11));
	CHECK(core_editorRedo());
	CHECK(readRec(1, r) && r.pos == 0.5);
	CHECK(readRec(2, r) && r.pos == 0.6 && r.idx == 9);
	CHECK(core_editorUndo());
	// Move id 1 (pos 0.25) into the next shard (2.5): appended after the 2.5 tie.
	CHECK(core_editorReplace(1, 2.5, 0.125, 2, 1, 0) == 10);
	CHECK(core_getLength() == 12);
	CHECK(readRec(0, r) && r.pos == 0.0);
	CHECK(readRec(1, r) && r.pos == 0.5);
	CHECK(readRec(9, r) && r.pos == 2.5 && r.dur == 0.0);
	CHECK(readRec(10, r) && r.pos == 2.5 && r.dur == 0.125 && r.idx == 2);
	CHECK(readRec(11, r) && r.pos == 2.75);
	CHECK(core_editorUndo());
	CHECK(readRec(1, r) && r.pos == 0.25 && r.dur == 0.0 && r.idx == 1);
	CHECK(readRec(9, r) && r.pos == 2.25);
	CHECK(readRec(11, r) && r.pos == 2.75);
	CHECK(core_editorRedo());
	CHECK(readRec(10, r) && r.pos == 2.5 && r.dur == 0.125);
	CHECK(core_editorUndo());

	// ---- copy never clears the redo stack ----
	loadSeedChart(path, seed);
	CHECK(core_editorAdd(5.0, 0.0, 3, 2, 1) == 12);
	CHECK(core_editorUndo());
	CHECK(core_getLength() == 12 && core_editorCanRedo());
	core_editorSelectAll();
	CHECK(core_editorCopy());
	CHECK(core_editorCanRedo());
	CHECK(core_editorRedo());
	CHECK(core_getLength() == 13);
	CHECK(readRec(12, r) && r.pos == 5.0 && r.idx == 3 && r.type == 2 && r.lane == 1);

	// ---- undo / redo: a long mixed sequence, exact at every step ----
	loadSeedChart(path, seed);
	core_editorClearSelection();
	std::vector<std::vector<Rec>> snaps;
	snaps.push_back(readAll());
	auto snap = [&]() { snaps.push_back(readAll()); };
	auto selectSpan = [&](int64_t a, int64_t b) {
		core_editorClearSelection();
		core_editorStageSelectionRange(a, b);
		core_editorSelectStaged();
	};
	CHECK(core_editorAdd(3.3, 0.4, 2, 1, 1) == 12);
	snap();
	selectSpan(2, 4);
	CHECK(core_editorShiftSelection(1, 1, 4, 2)); snap();
	CHECK(core_editorMirrorSelection()); snap();
	CHECK(core_editorRetypeHeld(2, 5) == 2); snap();
	CHECK(core_editorSetHoldDurationMs(2, 250.0, 50.0) == 2); snap();
	CHECK(core_editorCut()); snap();
	CHECK(core_editorPaste(6.0, 0, 0, 4, 2)); snap();
	selectSpan(0, 1);
	CHECK(core_editorRemove(1)); snap();
	CHECK(core_editorDeleteSelection()); snap();
	CHECK(snaps.size() == 10);
	CHECK(recsEq(readAll(), snaps[9]));
	for (int k = 9; k >= 1; --k) {
		CHECK(core_editorUndo());
		if (!recsEq(readAll(), snaps[(size_t)(k - 1)])) CHECK(!"undo state mismatch");
		checkSelectionInvariants();
	}
	CHECK(!core_editorCanUndo());
	CHECK(!core_editorUndo());
	CHECK(core_editorCanRedo());
	for (int k = 1; k <= 9; ++k) {
		CHECK(core_editorRedo());
		if (!recsEq(readAll(), snaps[(size_t)k])) CHECK(!"redo state mismatch");
		checkSelectionInvariants();
	}
	CHECK(!core_editorCanRedo());
	CHECK(!core_editorRedo());
	// Undo two, then a new edit must clear the redo stack.
	CHECK(core_editorUndo());
	CHECK(core_editorUndo());
	CHECK(core_editorCanRedo());
	const size_t lenBeforeNew = (size_t)core_getLength();
	const int64_t newId = core_editorAdd(9.5, 0.0, 0, 0, 0);
	CHECK(newId >= 0);
	CHECK((size_t)core_getLength() == lenBeforeNew + 1);
	CHECK(!core_editorCanRedo());
	CHECK(!core_editorRedo());
	CHECK(core_editorFindNoteByData(9.5, 0.0, 0, 0, 0) >= 0);

	// ---- undo history limit (256): the oldest command is dropped ----
	loadSeedChart(path, seed);
	CHECK(core_getLength() == 12);
	int addedCount = 0;
	for (int i = 0; i < 262; ++i) {
		const int64_t id = core_editorAdd(5.0 + 0.001 * i, 0.0, 0, 0, 0);
		if (id < 0) { CHECK(!"add failed"); break; }
		++addedCount;
	}
	CHECK(addedCount == 262);
	CHECK(core_getLength() == 274);
	int undone = 0;
	while (core_editorUndo()) ++undone;
	CHECK(undone == 256);
	CHECK(core_getLength() == 18);
	CHECK(!core_editorCanUndo());
	CHECK(core_editorCanRedo());

	// ---- paste redo replays the pasted notes, not the live clipboard ----
	{
		std::vector<fvc8::Note> none;
		loadSeedChart(path, none);
		CHECK(core_editorAdd(1.0, 0.0, 2, 0, 0) == 0);   // A: type 0, no duration
		CHECK(core_editorAdd(2.0, 0.125, 1, 1, 1) == 1); // B: type 1, hold 0.125
		Rec r;
		core_editorClearSelection();
		core_editorStageSelectionRange(0, 0);
		core_editorSelectStaged();
		CHECK(core_editorCopy());
		CHECK(core_editorPaste(8.0, 0, 0, 4, 2));
		const std::vector<Rec> afterPaste1 = readAll();
		CHECK(core_getLength() == 3);
		CHECK(readRec(2, r) && r.pos == 8.0 && r.idx == 0 && r.lane == 0 && r.type == 0 && r.dur == 0.0);
		CHECK(core_editorUndo());
		CHECK(core_getLength() == 2);
		CHECK(!core_editorHasSelection()); // the removed pasted note was selected
		// Copy a DIFFERENT note (B) while the paste is undone.
		core_editorStageSelectionRange(1, 1);
		core_editorSelectStaged();
		CHECK(core_editorCopy());
		CHECK(core_editorRedo());
		CHECK(core_getLength() == 3);
		CHECK(recsEq(readAll(), afterPaste1)); // still the ORIGINAL A copy
		CHECK(selectionIs(2, 2));
		CHECK(core_editorUndo());
		CHECK(core_getLength() == 2);
		CHECK(core_editorRedo());
		CHECK(recsEq(readAll(), afterPaste1));
		CHECK(core_editorUndo());
		// A fresh paste now uses the new clipboard (B lands with B's fields).
		CHECK(core_editorPaste(8.0, 0, 0, 4, 2));
		CHECK(core_getLength() == 3);
		CHECK(readRec(2, r) && r.pos == 8.0 && r.idx == 0 && r.lane == 0 && r.type == 1 && r.dur == 0.125);
		CHECK(core_editorUndo());
		CHECK(core_getLength() == 2);
		CHECK(core_editorRedo());
		CHECK(readRec(2, r) && r.pos == 8.0 && r.type == 1 && r.dur == 0.125);
	}

	core_destroyChart();
	fs::remove(tmpPath, ec);
}

static void testEditorMirrorDeep() {
	namespace fs = std::filesystem;
	const fs::path tmpPath = fs::temp_directory_path() / "fvc8_sendoff_editor_mirror.fvc";
	const std::string path = tmpPath.string();
	std::error_code ec;
	fs::remove(tmpPath, ec);

	std::vector<fvc8::Note> seed;
	seed.push_back(mk(0.1, 0.0, 1, 0, 0));   // A id 0
	seed.push_back(mk(0.2, 0.25, 3, 1, 0));  // B id 1
	seed.push_back(mk(0.3, 0.0, 7, 2, 0));   // C id 2
	seed.push_back(mk(1.1, 0.0, 1, 0, 0));   // D id 3
	loadSeedChart(path, seed);
	Rec r;

	// Empty selection: mirror is a no-op.
	CHECK(!core_editorMirrorSelection());

	// Only A (idx 1) and C (idx 7) selected: axis = 1..7, sum 8.
	core_editorClearSelectionStage();
	core_editorStageSelectionRange(0, 0);
	core_editorStageSelectionRange(2, 2);
	core_editorSelectStaged();
	CHECK(core_editorMirrorSelection());
	CHECK(readRec(0, r) && r.idx == 7 && r.lane == 0 && r.type == 0 && r.dur == 0.0 && r.pos == 0.1);
	CHECK(readRec(1, r) && r.idx == 3 && r.type == 1 && r.dur == 0.25); // unselected: unchanged
	CHECK(readRec(2, r) && r.idx == 1 && r.type == 2 && r.pos == 0.3);
	CHECK(readRec(3, r) && r.idx == 1);
	CHECK(core_editorSelectionRangeCount() == 2); // ids never move
	CHECK(core_editorUndo());
	CHECK(readRec(0, r) && r.idx == 1 && readRec(2, r) && r.idx == 7);
	CHECK(core_editorRedo());
	CHECK(readRec(0, r) && r.idx == 7 && readRec(2, r) && r.idx == 1);
	// Mirroring the selection again is an involution back to the seed values.
	CHECK(core_editorMirrorSelection());
	CHECK(readRec(0, r) && r.idx == 1 && readRec(2, r) && r.idx == 7);
	CHECK(core_editorUndo());
	CHECK(readRec(0, r) && r.idx == 7);
	CHECK(core_editorRedo());
	CHECK(readRec(0, r) && r.idx == 1);

	// Select all: axis 1..7 now also includes B (idx 3) and D (idx 1).
	core_editorSelectAll();
	CHECK(core_editorMirrorSelection());
	CHECK(readRec(0, r) && r.idx == 7);
	CHECK(readRec(1, r) && r.idx == 5);
	CHECK(readRec(2, r) && r.idx == 1);
	CHECK(readRec(3, r) && r.idx == 7);
	CHECK(core_editorUndo());
	CHECK(readRec(0, r) && r.idx == 1 && readRec(1, r) && r.idx == 3);
	CHECK(readRec(2, r) && r.idx == 7 && readRec(3, r) && r.idx == 1);
	CHECK(core_editorRedo());
	CHECK(readRec(0, r) && r.idx == 7 && readRec(1, r) && r.idx == 5);
	CHECK(core_editorUndo());

	// Single selected note: axis is its own column -> value unchanged, and
	// the flip still records / undoes cleanly.
	core_editorClearSelection();
	core_editorStageSelectionRange(1, 1);
	core_editorSelectStaged();
	CHECK(core_editorMirrorSelection());
	CHECK(readRec(1, r) && r.idx == 3);
	CHECK(core_editorUndo());
	CHECK(readRec(1, r) && r.idx == 3);
	// Mirror only selected ids, not the whole prefix/suffix of the range.
	core_editorClearSelection();
	core_editorStageSelectionRange(1, 2);
	core_editorSelectStaged();
	CHECK(core_editorMirrorSelection()); // idx 3 and 7 -> axis 3..7, sum 10
	CHECK(readRec(1, r) && r.idx == 7);
	CHECK(readRec(2, r) && r.idx == 3);
	CHECK(readRec(0, r) && r.idx == 1);
	CHECK(readRec(3, r) && r.idx == 1);
	CHECK(core_editorUndo());
	CHECK(readRec(1, r) && r.idx == 3 && readRec(2, r) && r.idx == 7);

	// Columns above 1023 (the old 0x3FF seed broke the axis here).
	core_destroyChart();
	std::vector<fvc8::Note> wide;
	wide.push_back(mk(0.1, 0.0, 1500, 0, 0));
	wide.push_back(mk(0.2, 0.0, 2500, 0, 0));
	wide.push_back(mk(0.3, 0.0, 1800, 0, 0));
	loadSeedChart(path, wide);
	core_editorSelectAll();
	CHECK(core_editorMirrorSelection());
	CHECK(readRec(0, r) && r.idx == 2500);
	CHECK(readRec(1, r) && r.idx == 1500);
	CHECK(readRec(2, r) && r.idx == 2200); // axis 1500..2500 -> sum 4000
	CHECK(core_editorUndo());
	CHECK(readRec(0, r) && r.idx == 1500 && readRec(1, r) && r.idx == 2500 && readRec(2, r) && r.idx == 1800);
	CHECK(core_editorRedo());
	CHECK(readRec(0, r) && r.idx == 2500);

	// Full 32-bit columns with the high bit set (unsigned axis arithmetic).
	core_destroyChart();
	std::vector<fvc8::Note> none;
	loadSeedChart(path, none);
	CHECK(core_getLength() == 0);
	const int64_t h0 = core_editorAdd(0.1, 0.0, -2, 0, 0); // idx 0xFFFFFFFE
	const int64_t h1 = core_editorAdd(0.2, 0.0, -5, 0, 0); // idx 0xFFFFFFFB
	CHECK(h0 == 0 && h1 == 1);
	core_editorSelectAll();
	CHECK(core_editorMirrorSelection()); // axis 0xFFFFFFFB..0xFFFFFFFE
	CHECK(readRec(0, r) && (uint32_t)r.idx == 0xFFFFFFFBu);
	CHECK(readRec(1, r) && (uint32_t)r.idx == 0xFFFFFFFEu);
	CHECK(core_editorUndo());
	CHECK(readRec(0, r) && (uint32_t)r.idx == 0xFFFFFFFEu);
	CHECK(readRec(1, r) && (uint32_t)r.idx == 0xFFFFFFFBu);
	CHECK(core_editorRedo());
	CHECK(readRec(0, r) && (uint32_t)r.idx == 0xFFFFFFFBu);
	CHECK(readRec(1, r) && (uint32_t)r.idx == 0xFFFFFFFEu);

	core_destroyChart();
	fs::remove(tmpPath, ec);
}

static void testEditorShiftDeep() {
	namespace fs = std::filesystem;
	const fs::path tmpPath = fs::temp_directory_path() / "fvc8_sendoff_editor_shift.fvc";
	const std::string path = tmpPath.string();
	std::error_code ec;
	fs::remove(tmpPath, ec);

	std::vector<fvc8::Note> seed;
	for (int i = 0; i < 16; ++i)
		seed.push_back(mk(0.1 + 0.2 * i, (i % 3 == 0) ? 0.05 : 0.0,
			(uint32_t)(i % 4), (uint32_t)(i % 3), (uint32_t)(i % 2)));
	loadSeedChart(path, seed);
	const std::vector<Rec> original = readAll();
	CHECK(original.size() == 16);

	auto wrapMod = [](int64_t v, int64_t m) -> uint32_t {
		if (m <= 1) return 0u;
		const int64_t r = v % m;
		return (uint32_t)(r < 0 ? r + m : r);
	};
	// Every note's index/lane must equal the wrap formula; pos/dur/type must
	// be untouched.
	auto shiftedEq = [&](const std::vector<Rec>& before, const std::vector<Rec>& after,
			int64_t dIdx, int64_t dLane, int64_t mania, int64_t strum) -> bool {
		if (before.size() != after.size()) return false;
		for (size_t i = 0; i < before.size(); ++i) {
			const Rec& a = before[i];
			const Rec& b = after[i];
			const uint32_t eIdx = wrapMod((int64_t)(uint32_t)a.idx + dIdx, mania);
			const uint32_t eLane = wrapMod((int64_t)a.lane + dLane, strum);
			if ((uint32_t)b.idx != eIdx || (uint32_t)b.lane != eLane) return false;
			if (a.pos != b.pos || a.dur != b.dur || a.type != b.type) return false;
		}
		return true;
	};
	// Only ids [lo..hi] may change; the rest of the chart must be untouched.
	auto onlyRangeChanged = [&](const std::vector<Rec>& before, const std::vector<Rec>& after,
			int64_t lo, int64_t hi) -> bool {
		if (before.size() != after.size()) return false;
		for (size_t i = 0; i < before.size(); ++i) {
			if ((int64_t)i >= lo && (int64_t)i <= hi) continue;
			if (!(before[i] == after[i])) return false;
		}
		return true;
	};

	// Empty selection and zero delta are no-ops.
	CHECK(!core_editorShiftSelection(1, 1, 4, 2));
	core_editorSelectAll();
	CHECK(!core_editorShiftSelection(0, 0, 4, 2));
	CHECK(!core_editorShiftSelection(4, 0, 4, 2)); // +4 mod 4 = no-op
	CHECK(!core_editorShiftSelection(0, 2, 4, 2)); // +2 mod 2 = no-op
	CHECK(!core_editorShiftSelection(4, 2, 4, 2)); // both wrap to no-op
	CHECK(!core_editorCanUndo()); // no history entries were pushed
	CHECK(core_getLength() == 16);

	// Index moving only: +1 mod 4. Lanes/types/positions/durations untouched.
	CHECK(core_editorShiftSelection(1, 0, 4, 2));
	CHECK(shiftedEq(original, readAll(), 1, 0, 4, 2));
	CHECK(selectionIs(0, 15));
	checkSelectionInvariants();
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), original));
	CHECK(core_editorRedo());
	CHECK(shiftedEq(original, readAll(), 1, 0, 4, 2));
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), original));

	// Index moving the other way: -1 wraps 0 -> 3.
	CHECK(core_editorShiftSelection(-1, 0, 4, 2));
	CHECK(shiftedEq(original, readAll(), -1, 0, 4, 2));
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), original));

	// Lane moving only: +1 and -1 mod 2 both flip the lane.
	CHECK(core_editorShiftSelection(0, 1, 4, 2));
	CHECK(shiftedEq(original, readAll(), 0, 1, 4, 2));
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), original));
	CHECK(core_editorShiftSelection(0, -1, 4, 2));
	CHECK(shiftedEq(original, readAll(), 0, -1, 4, 2));
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), original));

	// Lane moving with 4 strumlines: +1 mod 4.
	CHECK(core_editorShiftSelection(0, 1, 4, 4));
	CHECK(shiftedEq(original, readAll(), 0, 1, 4, 4));
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), original));

	// Both at once, then big deltas that reduce modulo the ranges.
	CHECK(core_editorShiftSelection(2, -1, 4, 2));
	CHECK(shiftedEq(original, readAll(), 2, -1, 4, 2));
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), original));
	static const std::vector<Rec> shiftedBig = [&] {
		CHECK(core_editorShiftSelection(1000003, 1000001, 4, 2));
		return readAll();
	}();
	CHECK(shiftedEq(original, shiftedBig, 1000003, 1000001, 4, 2));
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), original));
	CHECK(core_editorRedo());
	CHECK(recsEq(readAll(), shiftedBig));
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), original));

	// INT32_MIN deltas: canonicalized so undo's inverse cannot overflow.
	// Fresh chart whose columns fit mania=3 (i % 3) so the inverse is exact.
	{
		std::vector<fvc8::Note> seed3;
		for (int i = 0; i < 12; ++i)
			seed3.push_back(mk(0.1 + 0.2 * i, 0.0, (uint32_t)(i % 3), (uint32_t)(i % 2), (uint32_t)(i % 2)));
		loadSeedChart(path, seed3);
		const std::vector<Rec> orig3 = readAll();
		core_editorSelectAll();
		CHECK(core_editorShiftSelection((int32_t)0x80000000u, (int32_t)0x80000000u, 3, 3));
		CHECK(shiftedEq(orig3, readAll(), -2147483648LL, -2147483648LL, 3, 3));
		CHECK(core_editorUndo());
		CHECK(recsEq(readAll(), orig3));
		CHECK(core_editorRedo());
		CHECK(shiftedEq(orig3, readAll(), -2147483648LL, -2147483648LL, 3, 3));
		CHECK(core_editorUndo());
		CHECK(recsEq(readAll(), orig3));
		// Reload the main seed for the sub-range tests below.
		loadSeedChart(path, seed);
		core_editorSelectAll();
	}

	// Sub-range across the shard boundary: ids 1..6 span seconds 0 and 1.
	{
		core_editorClearSelection();
		core_editorStageSelectionRange(1, 6);
		core_editorSelectStaged();
		CHECK(core_editorShiftSelection(1, 1, 4, 2));
		const std::vector<Rec> after = readAll();
		CHECK(onlyRangeChanged(original, after, 1, 6));
		CHECK(shiftedEq(original, after, 1, 1, 4, 2) == false); // 0..15 not all shifted
		bool subOk = true;
		for (int i = 0; i < 16; ++i) {
			if (i < 1 || i > 6) continue;
			if ((uint32_t)after[(size_t)i].idx != wrapMod((int64_t)(uint32_t)original[(size_t)i].idx + 1, 4)
				|| (uint32_t)after[(size_t)i].lane != wrapMod((int64_t)original[(size_t)i].lane + 1, 2)
				|| after[(size_t)i].type != original[(size_t)i].type
				|| after[(size_t)i].pos != original[(size_t)i].pos
				|| after[(size_t)i].dur != original[(size_t)i].dur) subOk = false;
		}
		CHECK(subOk);
		CHECK(selectionIs(1, 6));
		CHECK(core_editorUndo());
		CHECK(recsEq(readAll(), original));
		CHECK(core_editorRedo());
		CHECK(recsEq(readAll(), after));
		CHECK(core_editorUndo());
		CHECK(recsEq(readAll(), original));
	}

	// Range lengths 1..9 cover the 4-note SSE2 blocks and every tail size.
	for (int len = 1; len <= 9; ++len) {
		core_editorClearSelection();
		core_editorStageSelectionRange(0, len - 1);
		core_editorSelectStaged();
		CHECK(core_editorShiftSelection(1, 1, 4, 2));
		const std::vector<Rec> after = readAll();
		CHECK(onlyRangeChanged(original, after, 0, len - 1));
		bool subOk = true;
		for (int i = 0; i < len; ++i) {
			if ((uint32_t)after[(size_t)i].idx != wrapMod((int64_t)(uint32_t)original[(size_t)i].idx + 1, 4)
				|| (uint32_t)after[(size_t)i].lane != wrapMod((int64_t)original[(size_t)i].lane + 1, 2)) subOk = false;
		}
		CHECK(subOk);
		CHECK(core_editorUndo());
		CHECK(recsEq(readAll(), original));
	}

	// Shift + mirror + undo/redo combination on a fresh sub-selection.
	loadSeedChart(path, seed);
	core_editorSelectAll();
	CHECK(core_editorShiftSelection(3, 1, 4, 2));
	const std::vector<Rec> afterShift = readAll();
	CHECK(shiftedEq(original, afterShift, 3, 1, 4, 2));
	CHECK(core_editorMirrorSelection());
	const std::vector<Rec> afterMirror = readAll();
	{
		uint32_t mn = 0xFFFFFFFFu, mx = 0;
		for (const Rec& e : afterShift) {
			if ((uint32_t)e.idx < mn) mn = (uint32_t)e.idx;
			if ((uint32_t)e.idx > mx) mx = (uint32_t)e.idx;
		}
		const uint32_t sum = mn + mx;
		bool mirOk = true;
		for (size_t i = 0; i < afterMirror.size(); ++i)
			if ((uint32_t)afterMirror[i].idx != sum - (uint32_t)afterShift[i].idx
				|| afterMirror[i].lane != afterShift[i].lane
				|| afterMirror[i].type != afterShift[i].type) mirOk = false;
		CHECK(mirOk);
	}
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), afterShift));
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), original));
	CHECK(core_editorRedo());
	CHECK(recsEq(readAll(), afterShift));
	CHECK(core_editorRedo());
	CHECK(recsEq(readAll(), afterMirror));

	// Out-of-range stored fields: 6 notes, two with idx >= mania and lane >=
	// strumlines. The SSE2 block check rejects the block and the exact
	// scalar wrap handles it (the scalar build must give the same values).
	core_destroyChart();
	std::vector<fvc8::Note> none;
	loadSeedChart(path, none);
	CHECK(core_editorAdd(0.1, 0.0, 7, 2, 3) == 0);
	CHECK(core_editorAdd(0.2, 0.0, 0, 1, 0) == 1);
	CHECK(core_editorAdd(0.3, 0.05, 3, 0, 1) == 2);
	CHECK(core_editorAdd(0.4, 0.0, 2, 2, 0) == 3);
	CHECK(core_editorAdd(0.5, 0.0, 4, 1, 1) == 4);
	CHECK(core_editorAdd(0.6, 0.0, 1, 0, 0) == 5);
	const std::vector<Rec> odd = readAll();
	core_editorSelectAll();
	CHECK(core_editorShiftSelection(1, 1, 4, 2));
	CHECK(shiftedEq(odd, readAll(), 1, 1, 4, 2));
	{
		Rec r;
		CHECK(readRec(0, r) && r.idx == 0 && r.lane == 0 && r.type == 2); // (7+1)%4, (3+1)%2
		CHECK(readRec(4, r) && r.idx == 1 && r.lane == 0 && r.type == 1); // (4+1)%4, (1+1)%2
	}
	const std::vector<Rec> oddShifted = readAll();
	CHECK(core_editorUndo());
	CHECK(shiftedEq(oddShifted, readAll(), -1, -1, 4, 2));
	CHECK(core_editorRedo());
	CHECK(recsEq(readAll(), oddShifted));

	// strumlineCount larger than the 8-bit lane field is capped at 256, so a
	// lane move can never spill into the type bits (SSE2 and scalar alike).
	core_destroyChart();
	{
		std::vector<fvc8::Note> wide;
		wide.push_back(mk(0.1, 0.0, 0, 5, 255));
		wide.push_back(mk(0.2, 0.0, 0, 7, 0));
		loadSeedChart(path, wide);
		const std::vector<Rec> wideSeed = readAll();
		core_editorSelectAll();
		CHECK(core_editorShiftSelection(0, 1, 4, 300));
		Rec wr;
		CHECK(readRec(0, wr) && wr.lane == 0 && wr.type == 5); // 255+1 -> 0 mod 256
		CHECK(readRec(1, wr) && wr.lane == 1 && wr.type == 7);
		CHECK(core_editorUndo());
		CHECK(recsEq(readAll(), wideSeed));
		CHECK(core_editorRedo());
		CHECK(readRec(0, wr) && wr.lane == 0 && wr.type == 5);
		CHECK(readRec(1, wr) && wr.lane == 1 && wr.type == 7);
	}

	// Large chart: 64 notes, all selected -> 16 SSE2 blocks; mirror + shift +
	// undo/redo.
	core_destroyChart();
	std::vector<fvc8::Note> big;
	for (int i = 0; i < 64; ++i)
		big.push_back(mk(0.125 * i, (i % 7 == 0) ? 0.0625 : 0.0,
			(uint32_t)(i % 4), (uint32_t)(i % 2), (uint32_t)(i % 2)));
	loadSeedChart(path, big);
	const std::vector<Rec> bigSeed = readAll();
	core_editorSelectAll();
	CHECK(core_editorShiftSelection(3, 1, 4, 2));
	CHECK(shiftedEq(bigSeed, readAll(), 3, 1, 4, 2));
	const std::vector<Rec> bigShifted = readAll();
	CHECK(core_editorMirrorSelection());
	{
		const std::vector<Rec> mir = readAll();
		bool mirOk = mir.size() == bigShifted.size();
		// After +3 mod 4 the columns are 3,0,1,2 -> axis 0..3 (sum 3).
		for (size_t i = 0; mirOk && i < mir.size(); ++i)
			mirOk = (uint32_t)mir[i].idx == 3u - (uint32_t)bigShifted[i].idx
				&& mir[i].lane == bigShifted[i].lane && mir[i].type == bigShifted[i].type
				&& mir[i].pos == bigShifted[i].pos && mir[i].dur == bigShifted[i].dur;
		CHECK(mirOk);
	}
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), bigShifted));
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), bigSeed));
	CHECK(core_editorRedo());
	CHECK(core_editorRedo());
	CHECK(core_editorUndo());
	CHECK(core_editorUndo());
	CHECK(recsEq(readAll(), bigSeed));

	core_destroyChart();
	fs::remove(tmpPath, ec);
}

// ---------------------------------------------------------------------------
// Direct tests of the store's range kernels (index bounds, mirror, shift).
// run_tests.bat builds this file with SSE2 and with /DFVC_EDIT_NO_SSE2; both
// builds must match the exact scalar reference on every range.
// ---------------------------------------------------------------------------
static void testRangeKernelsDeep() {
	uint32_t rng = 0x5EED1234u;
	auto nextRng = [&]() { rng = rng * 1664525u + 1013904223u; return rng; };
	auto wrapMod = [](int64_t v, uint32_t m) -> uint32_t {
		if (m <= 1u) return 0u;
		const int64_t r = v % (int64_t)m;
		return (uint32_t)(r < 0 ? r + m : r);
	};
	// 90 notes over 4 seconds with arbitrary columns (some high-bit), lanes
	// and types; sorted by position so adoptDecoded keeps the ids.
	std::vector<ChartNote> seed;
	for (int i = 0; i < 90; ++i) {
		const uint32_t r = nextRng();
		const uint32_t idx = (r % 7u == 0u) ? (r | 0x80000000u) : (r % 12u);
		const uint32_t lane = (r >> 8) & 0xFFu;
		const uint32_t type = (r >> 16) & 0xFFFFFFu;
		seed.push_back(packNote(0.037 * i, 0.0, idx, type, lane));
	}
	CHECK(seed.size() == 90);

	// ---- indexBoundsRange ----
	{
		ShardedNoteStore store;
		CHECK(store.adoptDecoded(std::vector<ChartNote>(seed)));
		for (int t = 0; t < 80; ++t) {
			const int64_t lo = (int64_t)(nextRng() % 104u) - 7;
			const int64_t hi = lo + (int64_t)(nextRng() % 30u) - 5;
			uint32_t mn = 0u, mx = 0u;
			const int64_t seen = store.indexBoundsRange(lo, hi, mn, mx);
			const int64_t rlo = std::max<int64_t>(0, lo);
			const int64_t rhi = std::min<int64_t>((int64_t)seed.size() - 1, hi);
			uint32_t rmn = 0xFFFFFFFFu, rmx = 0u;
			int64_t rseen = 0;
			if (rlo <= rhi) {
				for (int64_t i = rlo; i <= rhi; ++i) {
					const uint32_t v = seed[(size_t)i].idx;
					rmn = std::min(rmn, v);
					rmx = std::max(rmx, v);
					++rseen;
				}
			}
			CHECK(seen == rseen && mn == rmn && mx == rmx);
		}
		// Whole store, one note, empty range, inverted range.
		uint32_t mn = 0u, mx = 0u;
		CHECK(store.indexBoundsRange(0, 89, mn, mx) == 90);
		CHECK(store.indexBoundsRange(-10, 500, mn, mx) == 90);
		CHECK(store.indexBoundsRange(5, 5, mn, mx) == 1 && mn == seed[5].idx && mx == seed[5].idx);
		CHECK(store.indexBoundsRange(10, 9, mn, mx) == 0 && mn == 0xFFFFFFFFu && mx == 0u);
		CHECK(store.indexBoundsRange(200, 300, mn, mx) == 0 && mn == 0xFFFFFFFFu && mx == 0u);
	}

	// ---- mirrorIndexRange ----
	{
		for (int t = 0; t < 40; ++t) {
			ShardedNoteStore store;
			CHECK(store.adoptDecoded(std::vector<ChartNote>(seed)));
			const int64_t lo = (int64_t)(nextRng() % 100u) - 5;
			const int64_t hi = lo + (int64_t)(nextRng() % 25u) - 3;
			const uint32_t sum = nextRng();
			const int64_t flipped = store.mirrorIndexRange(lo, hi, sum);
			const int64_t rlo = std::max<int64_t>(0, lo);
			const int64_t rhi = std::min<int64_t>((int64_t)seed.size() - 1, hi);
			const int64_t rflipped = rlo <= rhi ? (rhi - rlo + 1) : 0;
			CHECK(flipped == rflipped);
			bool ok = true;
			for (int i = 0; i < 90; ++i) {
				const uint32_t expectIdx = (i >= rlo && i <= rhi) ? (uint32_t)(sum - seed[(size_t)i].idx) : seed[(size_t)i].idx;
				double p = 0.0, d = 0.0;
				uint64_t k = 0;
				if (!store.getNoteFields(i, p, d, k)) ok = false;
				if ((uint32_t)(k >> 32) != expectIdx || (uint32_t)k != seed[(size_t)i].kindLo
						|| p != seed[(size_t)i].pos || d != seed[(size_t)i].dur) ok = false;
			}
			CHECK(ok);
			// Mirroring the same range twice is the identity (unsigned wrap).
			CHECK(store.mirrorIndexRange(lo, hi, sum) == rflipped);
			bool backOk = true;
			for (int i = 0; i < 90; ++i) {
				double p = 0.0, d = 0.0;
				uint64_t k = 0;
				if (!store.getNoteFields(i, p, d, k)) backOk = false;
				if ((uint32_t)(k >> 32) != seed[(size_t)i].idx || (uint32_t)k != seed[(size_t)i].kindLo) backOk = false;
			}
			CHECK(backOk);
		}
		// Inverted / out-of-store ranges are no-ops that report 0.
		ShardedNoteStore store;
		CHECK(store.adoptDecoded(std::vector<ChartNote>(seed)));
		CHECK(store.mirrorIndexRange(10, 9, 3u) == 0);
		CHECK(store.mirrorIndexRange(500, 600, 3u) == 0);
		CHECK(store.mirrorIndexRange(-20, -1, 3u) == 0);
	}

	// ---- shiftRange ----
	{
		for (int t = 0; t < 64; ++t) {
			const int32_t dIdx = (int32_t)nextRng();
			const int32_t dLane = (int32_t)nextRng();
			uint32_t mania = 1u, strum = 1u;
			switch (nextRng() % 7u) {
			case 0: mania = 4; strum = 2; break;
			case 1: mania = 1u + nextRng() % 9u; strum = 1u + nextRng() % 4u; break;
			case 2: mania = 4; strum = 256; break;
			case 3: mania = 4; strum = 300; break; // capped at 256 in the kernel
			case 4: mania = 0x40000000u + (nextRng() & 0xFFFFu); strum = 2; break; // SSE2 fast path off
			case 5: mania = 1; strum = 1; break;
			default: mania = 9; strum = 9; break;
			}
			const uint32_t effMania = mania < 1u ? 1u : mania;
			const uint32_t effStrum = strum < 1u ? 1u : (strum > 256u ? 256u : strum);
			ShardedNoteStore store;
			CHECK(store.adoptDecoded(std::vector<ChartNote>(seed)));
			const int64_t lo = (int64_t)(nextRng() % 100u) - 5;
			const int64_t hi = lo + (int64_t)(nextRng() % 30u) - 3;
			const int64_t shifted = store.shiftRange(lo, hi, dIdx, dLane, mania, strum);
			const int64_t rlo = std::max<int64_t>(0, lo);
			const int64_t rhi = std::min<int64_t>((int64_t)seed.size() - 1, hi);
			CHECK(shifted == (rlo <= rhi ? (rhi - rlo + 1) : 0));
			bool ok = true;
			for (int i = 0; i < 90; ++i) {
				const uint32_t oldLane = seed[(size_t)i].kindLo & 0xFFu;
				const uint32_t oldType = (seed[(size_t)i].kindLo >> 8) & 0xFFFFFFu;
				const bool inRange = (i >= rlo && i <= rhi);
				const uint32_t expectIdx = inRange
					? wrapMod((int64_t)(uint64_t)seed[(size_t)i].idx + dIdx, effMania)
					: seed[(size_t)i].idx;
				const uint32_t expectLane = inRange ? wrapMod((int64_t)oldLane + dLane, effStrum) : oldLane;
				double p = 0.0, d = 0.0;
				uint64_t k = 0;
				if (!store.getNoteFields(i, p, d, k)) ok = false;
				if ((uint32_t)(k >> 32) != expectIdx) ok = false;
				if ((uint32_t)(k & 0xFFu) != expectLane) ok = false;
				if (((uint32_t)k >> 8) != oldType) ok = false; // type bits untouched
				if (p != seed[(size_t)i].pos || d != seed[(size_t)i].dur) ok = false;
			}
			CHECK(ok);
		}
		ShardedNoteStore store;
		CHECK(store.adoptDecoded(std::vector<ChartNote>(seed)));
		CHECK(store.shiftRange(10, 9, 1, 1, 4, 2) == 0);
		CHECK(store.shiftRange(500, 600, 1, 1, 4, 2) == 0);
		// mania 0 / strumlineCount 0 behave as 1 (no column/lane movement).
		CHECK(store.shiftRange(0, 89, 5, 7, 0, 0) == 90);
		bool zeroOk = true;
		for (int i = 0; i < 90; ++i) {
			double p = 0.0, d = 0.0;
			uint64_t k = 0;
			if (!store.getNoteFields(i, p, d, k)) zeroOk = false;
			// idx wraps to 0 mod 1 and lane to 0 mod 1; the type stays.
			if ((uint32_t)(k >> 32) != 0u || (uint32_t)k != (seed[(size_t)i].kindLo & 0xFFFFFF00u)) zeroOk = false;
		}
		CHECK(zeroOk);
	}
}

// ---------------------------------------------------------------------------
// Selection mirroring: mirror twice on the same selection restores the notes,
// mirror never moves the selected ids, and undo/redo replay the flip exactly.
// ---------------------------------------------------------------------------
static void testMirrorTwiceAndSelectionStable() {
	namespace fs = std::filesystem;
	const fs::path tmpPath = fs::temp_directory_path() / "fvc8_sendoff_editor_mirror2.fvc";
	const std::string path = tmpPath.string();
	std::error_code ec;
	fs::remove(tmpPath, ec);

	std::vector<fvc8::Note> seed;
	uint32_t rng = 0x0DDBA11u;
	auto nextRng = [&]() { rng = rng * 1664525u + 1013904223u; return rng; };
	for (int i = 0; i < 24; ++i)
		seed.push_back(mk(0.0625 * i, (i % 6 == 0) ? 0.0625 : 0.0,
			nextRng() % 4000u, nextRng() % 4u, nextRng() % 3u));
	loadSeedChart(path, seed);
	const std::vector<Rec> original = readAll();
	for (int t = 0; t < 20; ++t) {
		loadSeedChart(path, seed);
		core_editorClearSelection();
		const int64_t lo = (int64_t)(nextRng() % 24u);
		const int64_t hi = std::min<int64_t>(23, lo + (int64_t)(nextRng() % 10u));
		core_editorStageSelectionRange(lo, hi);
		core_editorSelectStaged();
		const int64_t size0 = core_editorSelectionSize();
		CHECK(core_editorMirrorSelection());
		// Selection ids are unchanged by mirroring.
		CHECK(selectionIs(lo, hi));
		CHECK(core_editorSelectionSize() == size0);
		const std::vector<Rec> once = readAll();
		bool onlySelectedChanged = true;
		for (size_t i = 0; i < once.size(); ++i) {
			const bool sel = (int64_t)i >= lo && (int64_t)i <= hi;
			if (!sel && !(once[i] == original[i])) onlySelectedChanged = false;
			if (sel && (once[i].pos != original[i].pos || once[i].dur != original[i].dur
					|| once[i].type != original[i].type || once[i].lane != original[i].lane)) onlySelectedChanged = false;
		}
		CHECK(onlySelectedChanged);
		CHECK(recsEq(readAll(), once));
		// Second mirror on the same selection = identity.
		CHECK(core_editorMirrorSelection());
		CHECK(recsEq(readAll(), original));
		CHECK(selectionIs(lo, hi));
		// Undo twice -> mirrored once; redo twice -> identity.
		CHECK(core_editorUndo());
		CHECK(recsEq(readAll(), once));
		CHECK(core_editorUndo());
		CHECK(recsEq(readAll(), original));
		CHECK(core_editorRedo());
		CHECK(recsEq(readAll(), once));
		CHECK(core_editorRedo());
		CHECK(recsEq(readAll(), original));
		checkSelectionInvariants();
	}
	core_destroyChart();
	fs::remove(tmpPath, ec);
}

// ---------------------------------------------------------------------------
// Randomized editor state-machine test: a long mixed sequence of add,
// remove, toggle, staged select, select-all, mirror, shift, copy, cut, paste,
// delete, hold/retype, undo and redo. After every step the selection
// invariants and the store's position order are checked; every 10 steps the
// live chart is saved and decoded through FVC8 to prove the editor store and
// the codec agree. At the end, undoing every command must restore the seed
// chart bit-exact and redoing every command must restore the final chart.
// ---------------------------------------------------------------------------
static void testEditorRandomModel() {
	namespace fs = std::filesystem;
	const fs::path tmpPath = fs::temp_directory_path() / "fvc8_sendoff_editor_random.fvc";
	const std::string path = tmpPath.string();
	std::error_code ec;
	fs::remove(tmpPath, ec);

	std::vector<fvc8::Note> seed;
	for (int i = 0; i < 24; ++i)
		seed.push_back(mk(0.125 * i + 0.0625 * (i % 3), (i % 4 == 0) ? 0.0625 : 0.0,
			(uint32_t)(i % 4), (uint32_t)(i % 3), (uint32_t)(i % 2)));
	loadSeedChart(path, seed);
	const std::vector<Rec> initial = readAll();
	CHECK(core_getLength() == 24);

	uint32_t rng = 0xA11CE5u;
	auto nextRng = [&]() { rng = rng * 1664525u + 1013904223u; return rng; };
	auto storeSorted = [&]() -> bool {
		const std::vector<Rec> all = readAll();
		if ((int64_t)all.size() != core_getLength()) return false;
		for (size_t i = 1; i < all.size(); ++i)
			if (all[i].pos < all[i - 1].pos) return false;
		return true;
	};
	bool ok = true;
	for (int step = 0; step < 150 && ok; ++step) {
		const uint32_t r = nextRng();
		const int64_t len = core_getLength();
		const uint32_t lenU = (uint32_t)(len > 0 ? len : 0);
		switch (r % 11u) {
		case 0: { // add
			const double pos = 0.0625 * (double)((r >> 8) % 40u);
			const double dur = (((r >> 16) % 4u) == 0u) ? 0.0625 * (double)(1u + ((r >> 20) % 4u)) : 0.0;
			core_editorAdd(pos, dur, (int32_t)((r >> 24) % 4u), (int32_t)((r >> 28) % 3u), (int32_t)((r >> 4) % 2u));
			break;
		}
		case 1: { // toggle a random id (sometimes invalid)
			const int64_t id = (int64_t)(nextRng() % (lenU + 4u)) - 2;
			core_editorToggleSelected(id);
			break;
		}
		case 2: { // staged select of a random span
			const int64_t a = (int64_t)(nextRng() % (lenU + 4u)) - 2;
			const int64_t b = a + (int64_t)(nextRng() % 7u) - 2;
			core_editorClearSelectionStage();
			core_editorStageSelectionRange(a, b);
			core_editorSelectStaged();
			break;
		}
		case 3: { // staged union add of a random span
			const int64_t a = (int64_t)(nextRng() % (lenU + 4u)) - 2;
			const int64_t b = a + (int64_t)(nextRng() % 7u) - 2;
			core_editorClearSelectionStage();
			core_editorStageSelectionRange(a, b);
			core_editorAddStagedToSelection();
			break;
		}
		case 4: { // select all / clear
			if (nextRng() & 1u) core_editorSelectAll();
			else core_editorClearSelection();
			break;
		}
		case 5: { // mirror
			core_editorMirrorSelection();
			break;
		}
		case 6: { // shift columns / lanes (in-range mania 4, strumlines 2)
			const int32_t dIdx = (int32_t)(nextRng() % 11u) - 5;
			const int32_t dLane = (int32_t)(nextRng() % 7u) - 3;
			core_editorShiftSelection(dIdx, dLane, 4, 2);
			break;
		}
		case 7: { // copy / paste
			if (core_editorHasSelection() && (nextRng() & 1u)) core_editorCopy();
			const double at = 0.0625 * (double)(nextRng() % 40u);
			core_editorPaste(at, (int32_t)(nextRng() % 4u), (int32_t)(nextRng() % 2u), 4, 2);
			break;
		}
		case 8: { // remove a random id, delete the selection or cut it
			const uint32_t pick = nextRng() % 3u;
			if (pick == 0u) core_editorRemove((int64_t)(nextRng() % (lenU + 2u)) - 1);
			else if (pick == 1u) core_editorDeleteSelection();
			else core_editorCut();
			break;
		}
		case 9: { // hold duration / retype on a random id
			if (len > 0) {
				const int64_t id = (int64_t)(nextRng() % lenU);
				if (nextRng() & 1u) core_editorSetHoldDurationMs(id, 50.0 * (double)(nextRng() % 8u), 50.0);
				else core_editorRetypeHeld(id, (int32_t)(nextRng() % 5u));
			}
			break;
		}
		default: { // undo / redo
			if (nextRng() & 1u) core_editorUndo();
			else core_editorRedo();
			break;
		}
		}
		if (!storeSorted()) { CHECK(!"store order broke"); ok = false; break; }
		checkSelectionInvariants();
		if (step % 10 == 9) {
			CHECK(core_saveChart());
			const std::vector<uint8_t> bytes = readFileBytes(path);
			std::vector<fvc8::Note> dec;
			if (!fvc8::decodeFile(bytes.data(), bytes.size(), dec)) {
				CHECK(!"random editor save did not decode");
				ok = false;
				break;
			}
			std::vector<Rec> decRec;
			decRec.reserve(dec.size());
			for (const fvc8::Note& n : dec) {
				Rec rr;
				rr.pos = n.pos; rr.dur = n.dur;
				rr.idx = (int32_t)n.idx; rr.type = (int32_t)n.type; rr.lane = (int32_t)n.lane;
				decRec.push_back(rr);
			}
			std::stable_sort(decRec.begin(), decRec.end(), [](const Rec& a, const Rec& b) { return a.pos < b.pos; });
			CHECK(recsEq(decRec, readAll()));
		}
	}
	CHECK(ok);
	const std::vector<Rec> finalState = readAll();
	// Fewer than the 256-command history limit: undo everything -> seed chart.
	int undone = 0;
	while (core_editorUndo()) {
		++undone;
		checkSelectionInvariants();
	}
	CHECK(undone > 0);
	CHECK(recsEq(readAll(), initial));
	CHECK(!core_editorCanUndo());
	// Redo everything -> the final state bit-exact.
	int redone = 0;
	while (core_editorRedo()) {
		++redone;
		checkSelectionInvariants();
	}
	CHECK(redone == undone);
	CHECK(recsEq(readAll(), finalState));
	CHECK(!core_editorCanRedo());
	// The final chart reloads from its own save with identical ids and fields.
	CHECK(core_saveChart());
	core_destroyChart();
	core_loadChart(path.c_str());
	CHECK(core_getLength() == (int64_t)finalState.size());
	CHECK(recsEq(readAll(), finalState));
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
	testNativeEditorTool();
	testEditorSelectionDeep();
	testEditorRemapAndHistoryDeep();
	testEditorMirrorDeep();
	testEditorShiftDeep();
	testRangeKernelsDeep();
	testMirrorTwiceAndSelectionStable();
	testEditorRandomModel();
	std::printf("test_note_tools: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
