package underlying.data.chart;

/**
 * One flat feed record for the note loop.
 *
 * The spawner owns ONE MetaNoteCmd and refills it from the chart store
 * (File.readCmd) for each note. The note pool copies these fields into
 * the stable per-slot MetaNote, so the hot loop never allocates a
 * MetaNote object per note, per frame — the spam-section GC spike.
 *
 * Units match MetaNote: position/duration are SECONDS; index/type/lane
 * are the decoded kind word.
 * @since Development
**/
@:publicFields
class MetaNoteCmd {
	var position:Float; // seconds (real chart time — judgement)
	var renderPosition:Float; // seconds (ghost-overlapped row — render only)
	var duration:Float; // seconds
	var kind:Int64;     // (idx:32 << 32) | (type:24 << 8) | lane:8
	var index:Int;
	var type:Int;
	var lane:Int;

	// 0.03 ms run skip: how many consecutive same-lane/type/duration notes
	// this head stands for (>= 1), and the last member's global index.
	// The note loop advances by overlapCount; the pool copies the value to
	// the sprite's notesInOne/addedAlpha and to the stable MetaNote, so
	// rendering and scoring count the folded notes exactly once.
	var overlapCount:Int;
	var overlapTail:Int64;

	inline function new() {
		position = 0;
		renderPosition = 0;
		duration = 0;
		kind = 0;
		index = 0;
		type = 0;
		lane = 0;
		overlapCount = 1;
		overlapTail = 0;
	}

	inline function setFields(pos:Float, dur:Float, k:Int64) {
		position = pos;
		renderPosition = pos;
		duration = dur;
		kind = k;
		index = MetaNote.kindIndex(k);
		type = MetaNote.kindType(k);
		lane = MetaNote.kindLane(k);
		overlapCount = 1;
		overlapTail = 0;
	}
}
