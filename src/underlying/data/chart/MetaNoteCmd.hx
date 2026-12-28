package underlying.data.chart;

/**
 * One flat feed record for the note loop.
 *
 * The spawner owns ONE MetaNoteCmd and fills it from the flat stream fields
 * (timePos/timeDur/timeKind) for each note. The note pool copies these
 * fields into the stable per-slot MetaNote, so the hot loop never allocates
 * a MetaNote object per note, per frame — the spam-section GC spike.
 *
 * Units match MetaNote: position is SECONDS, duration is MILLISECONDS;
 * index/type/lane are the decoded kind word.
 * @since Development
**/
@:publicFields
class MetaNoteCmd {
	var position:Float; // seconds (real chart time — judgement)
	var renderPosition:Float; // seconds (ghost-overlapped row — render only)
	var duration:Float; // milliseconds
	var kind:Int64;     // (idx:32 << 32) | (type:24 << 8) | lane:8
	var index:Int;
	var type:Int;
	var lane:Int;

	inline function new() {
		position = 0;
		renderPosition = 0;
		duration = 0;
		kind = 0;
		index = 0;
		type = 0;
		lane = 0;
	}

	inline function setFields(pos:Float, dur:Float, k:Int64) {
		position = pos;
		renderPosition = pos;
		kind = k;
		index = File.kindIndex(k);
		type = File.kindType(k);
		lane = File.kindLane(k);
		duration = dur;
	}
}
