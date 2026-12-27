package underlying.data.chart;

/**
 * This is the in-RAM form of a chart note. The on-disk FVC8 format stores
 * the note element itself as pure float64s — [float64 position (sign bit
 * = duration follows)][float64 duration] — while the lane/type/index
 * increment markers live in the shard (see include/chart_format.h). In RAM
 * the note stays this 24-byte record (192 bits — three 64-bit lanes):
 *   [0..63]   position (float64 seconds, the exact source double)
 *   [64..127] duration (float64 milliseconds, the exact source double; 0 = no duration)
 *   [128..159] index (column within the strumline, 32-bit)
 *   [160..183] type (notetype, 24-bit)
 *   [184..191] lane (strumline id, 8-bit)
 * The lane is stored ON the note — the chart editor needs a per-note
 * lane property. The three-lane layout is CPU-shaped: one note is one
 * AVX-256 load, and the codec encodes/decodes whole segments on
 * 2/4 threads. Positions are seconds (the JSON's ms/1000.0) and
 * durations are milliseconds (the JSON's ms); both are the EXACT doubles
 * the source chart carried — preserved bit-exact through FVC8 end to end.
 * @since Development
 */
@:publicFields
abstract MetaNote(MetaNoteImpl) from MetaNoteImpl to MetaNoteImpl {
	// Kind word layout: (idx:32 << 32) | (type:24 << 8) | lane:8.
	// The packing and decoding live in the C++ chart extern (File).

	// Constructor
	inline function new(position:Float, duration:Float, index:Int, type:Int, lane:Int = -1) {
		// lane < 0 lets the extern apply the default routing (type 0 ->
		// strumline 0 opponent, else 1 player).
		this = new MetaNoteImpl(position, duration, File.packNoteKind(index, type, lane));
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
		return File.noteFieldsEqual(a.position, a.duration, a.kindWord, b.position, b.duration, b.kindWord);
	}

	inline static function sameFields(a:MetaNote, pos:Float, dur:Float, idx:Int, typ:Int, lane:Int):Bool {
		// Field comparison lives in the C++ chart extern (File).
		return File.noteFieldsEqual(a.position, a.duration, a.kindWord, pos, dur, File.packNoteKind(idx, typ, lane));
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

	// Immutable core fields
	var position(get, never):Float;   // SECONDS (float64, exact)
	var duration(get, never):Float;   // MILLISECONDS (float64, exact)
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
	// definition. The bit work lives in the C++ chart extern (File).
	inline static function kindIndex(kind:Int64):Int {
		return File.kindIndex(kind);
	}

	inline static function kindType(kind:Int64):Int {
		return File.kindType(kind);
	}

	inline static function kindLane(kind:Int64):Int {
		return File.kindLane(kind);
	}

	// Time conversion — positions are seconds, durations are milliseconds.
	// The four helpers keep their call sites valid; the arithmetic lives
	// in the C++ chart extern (File).
	static var MS_PER_SECOND:Float = 1000.0;

	// Convert song time (ms) to note position (seconds)
	inline static function floatToMetaNotePosition(f:Float):Float {
		return File.msToNotePosition(f);
	}

	// Convert note position (seconds) to song time (ms)
	inline static function metaNotePositionToSongTime(pos:Float):Float {
		return File.notePositionToMs(pos);
	}

	// duration is milliseconds (same unit on both sides; helpers stay identity)
	inline static function intToMetaNoteDuration(i:Float):Float {
		return File.msToNoteDuration(i);
	}

	inline static function floatDurationToInt(i:Float):Float {
		return File.noteDurationToMs(i);
	}
}

/**
 * The underlying struct implementation of the MetaNote class, to be specific.
 * The three 64-bit lanes of the 24-byte record: pos | dur | kind.
 */
#if cpp
@:unreflective
#end
@:struct
class MetaNoteImpl {
	public var pos:Float;   // seconds — exact source double
	public var dur:Float;   // milliseconds — exact double (0 = no duration)
	public var kind:Int64;  // (idx:32 << 32) | (type:24 << 8) | lane:8

	public inline function new(pos, dur, kind) {
		this.pos = pos;
		this.dur = dur;
		this.kind = kind;
	}
}
