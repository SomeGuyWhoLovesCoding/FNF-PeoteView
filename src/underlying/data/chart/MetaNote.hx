package underlying.data.chart;

/**
 * This is the source of the single note element at the chart format.
 * It's that small. 24 byte chart format (192 bits — three 64-bit lanes):
 *   [0..63]   position (float64 seconds, the exact source double)
 *   [64..127] duration (float64 seconds, the exact source double; 0 = tap)
 *   [128..159] index (column within the strumline, 32-bit)
 *   [160..183] type (notetype, 24-bit)
 *   [184..191] lane (strumline id, 8-bit)
 * The lane is stored ON the note — the chart editor needs a per-note
 * lane property. The three-lane layout is CPU-shaped: one note is one
 * AVX-256 load, and the codec encodes/decodes whole segments on
 * 2/4 threads. Positions and durations are the EXACT doubles the
 * source chart carried (the JSON's ms/1000.0) — preserved bit-exact
 * through the FVC6 chart codec end to end.
 * @since Development
 */
@:publicFields
abstract MetaNote(MetaNoteImpl) from MetaNoteImpl to MetaNoteImpl {
	// Kind word layout: (idx:32 << 32) | (type:24 << 8) | lane:8
	static var IDX_SHIFT:Int = 32;
	static var TYPE_SHIFT:Int = 8;
	static var LANE_MASK:Int64 = Int64.ofInt(0xFF);
	static var TYPE_MASK:Int64 = Int64.ofInt(0xFFFFFF);
	static var IDX_MASK:Int64 = Int64.make(0xFFFFFFFF, 0); // high 32 bits

	// Constructor
	inline function new(position:Float, duration:Float, index:Int, type:Int, lane:Int = -1) {
		// lane defaults to the routing the type implies (type 0 ->
		// strumline 0 opponent, else 1 player) — callers that KNOW the
		// lane pass it explicitly.
		var laneVal:Int = (lane < 0) ? (type == 0 ? 0 : 1) : lane;
		this = new MetaNoteImpl(position, duration,
			(Int64.ofInt(index) << IDX_SHIFT)
			| (Int64.ofInt(type & 0xFFFFFF) << TYPE_SHIFT)
			| Int64.ofInt(laneVal & 0xFF));
	}

	/**
	 * Refills this note in place. The note pool keeps one MetaNote per
	 * visible chart slot and refills it each frame, so a spam section does
	 * not allocate one heap MetaNote for every note, every frame.
	 */
	inline function setFields(newPos:Float, newDur:Float, newKind:Int64) {
		this.pos = newPos;
		this.dur = newDur;
		this.kind = newKind;
	}

	/**
	 * Full immutable-state compare. NotePool uses this to detect a chart
	 * shift: object identity is NOT usable because note reads build a
	 * fresh wrapper, so `a != b` was always true and every despawn
	 * recycled the whole window.
	 */
	inline static function sameNote(a:MetaNote, b:MetaNote):Bool {
		return sameFields(a, b.position, b.duration, b.index, b.type, b.lane);
	}

	inline static function sameFields(a:MetaNote, pos:Float, dur:Float, idx:Int, typ:Int, lane:Int):Bool {
		return a.position == pos
			&& a.duration == dur
			&& a.index == idx
			&& a.type == typ
			&& a.lane == lane;
	}

	/**
	 * The raw (idx:32 << 32) | (type:24 << 8) | lane:8 word. Exposed so a
	 * caller that already holds a MetaNote can refill a MetaNoteCmd
	 * without a chart read (NoteSpawner's reuse path).
	**/
	var kindWord(get, never):Int64;

	inline function get_kindWord():Int64 {
		return this.kind;
	}

	// 0.03 ms run skip multiplicity: the number of chart notes this one
	// sprite/head stands for (1 = no fold). It is NOT part of the 24-byte
	// chart record; the note pool writes it from MetaNoteCmd each frame,
	// and scoring uses it so a folded run still counts every note.
	var overlap(get, set):Int;

	inline function get_overlap():Int {
		return this.overlap;
	}

	inline function set_overlap(value:Int):Int {
		return this.overlap = value;
	}

	// Immutable core fields
	var position(get, never):Float;   // SECONDS (float64, exact)
	var duration(get, never):Float;   // SECONDS (float64, exact)
	var index(get, never):Int;
	var type(get, never):Int;
	var lane(get, never):Int;

	// Getters
	inline function get_position():Float {
		return this.pos;
	}

	inline function get_duration():Float {
		return this.dur;
	}

	inline function get_index():Int {
		return kindIndex(this.kind);
	}

	inline function get_type():Int {
		return kindType(this.kind);
	}

	inline function get_lane():Int {
		return kindLane(this.kind);
	}

	// Static decoders, shared with MetaNoteCmd so the kind word has ONE
	// definition. Mask the HIGH 32 bits FIRST, then shift them down:
	// masking after the shift erased every index.
	inline static function kindIndex(kind:Int64):Int {
		return Int64.toInt((kind & IDX_MASK) >> IDX_SHIFT);
	}

	inline static function kindType(kind:Int64):Int {
		return Int64.toInt((kind >> TYPE_SHIFT) & TYPE_MASK);
	}

	inline static function kindLane(kind:Int64):Int {
		return Int64.toInt(kind & LANE_MASK);
	}

	// Time conversion — units are SECONDS on the wire now.
	// The four legacy-named helpers keep their call sites valid:
	//   floatToMetaNotePosition(f): song-position Float (ms) -> note position (seconds)
	//   metaNotePositionToSongTime(pos): note position (seconds) -> song-position Float (ms)
	//   intToMetaNoteDuration(i): sustain ms -> note duration (seconds)
	//   floatDurationToInt(f): note duration (seconds) -> sustain ms
	static var MS_PER_SECOND:Float = 1000.0;

	// Convert song time (ms) to note position (seconds) — exact division
	inline static function floatToMetaNotePosition(f:Float):Float {
		return f / MS_PER_SECOND;
	}

	// Convert note position (seconds) to song time (ms)
	inline static function metaNotePositionToSongTime(pos:Float):Float {
		return pos * MS_PER_SECOND;
	}

	// duration is seconds now — convert to/from ms accordingly
	inline static function intToMetaNoteDuration(i:Float):Float {
		return i / MS_PER_SECOND;
	}

	inline static function floatDurationToInt(i:Float):Float {
		return i * MS_PER_SECOND;
	}
}

/**
 * The underlying struct implementation of the MetaNote class. The
 * THREE CHART LANES are pos | dur | kind (the 24-byte record). `overlap`
 * is runtime-only multiplicity from the 0.03 ms run skip; it is never
 * written to the chart file.
 */
#if cpp
@:unreflective
#end
@:struct
class MetaNoteImpl {
	public var pos:Float;   // seconds — exact source double
	public var dur:Float;   // seconds — exact double (0 = tap)
	public var kind:Int64;  // (idx:32 << 32) | (type:24 << 8) | lane:8
	public var overlap:Int; // render/score multiplicity (not chart data)

	public inline function new(pos, dur, kind) {
		this.pos = pos;
		this.dur = dur;
		this.kind = kind;
		this.overlap = 1;
	}
}
