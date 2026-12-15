package underlying.rhythm;

/**
 * Note virtual buffer to check the range of note "elements" that need to be rendered,
 * in order to do an optimization trick like "ambient note occlusion" for you, with some visual tricks.
 * The fake note overlap really helps solidify things, since you
 * don't normally render more than a million sprites anyway.
 * @since Development
**/
@:publicFields
class NoteVB {
	/**
	 * 3 dimensional note lengths, for convenience.
	**/
	var noteLength(default, null):Array<Array<Int>>;

	/**
	 * 3 dimensional sustain lengths, for convenience.
	**/
	var sustainLength(default, null):Array<Array<Int>>;

	// High-water marks per (lane,index): the largest slot count ever written
	// since the last clear(). clear() nulls object refs up to the cap, so no
	// stale VirtualNote/VirtualSustain refs stay rooted in the inner arrays.
	var noteCap(default, null):Array<Array<Int>>;
	var sustainCap(default, null):Array<Array<Int>>;

	// Touched-slot registry: which (lane,index) pairs were written this
	// frame. Lets clear() reset only what was actually used instead of
	// scanning all lane×index length arrays every frame.
	var touchedNoteLane:Array<Int>;
	var touchedNoteIdx:Array<Int>;
	var touchedNoteCount:Int;
	var touchedSusLane:Array<Int>;
	var touchedSusIdx:Array<Int>;
	var touchedSusCount:Int;

	// Per-pair "used in the frame being cleared" flags. clear() shrinks
	// the arrays of pairs that were NOT used, so a dense section's
	// high-water arrays are freed as soon as the scroll leaves it — the
	// touched lists alone would keep those arrays alive forever (the
	// sparse editor section still paid for the spam-time arrays).
	var touchedNoteFlag:Array<Array<Bool>>;
	var touchedSusFlag:Array<Array<Bool>>;

	/**
	 * This array and the one below are not meant to be touched. They are just a small virtual buffer meant to grow continuously if the rendered note count ever reaches above `length`.
	 * And yes, they are 3 dimensional so they're easy to make note jack optimizations out of.
	**/
	var sustains(default, null):Array<Array<Array<VirtualSustain>>>;

	var notes(default, null):Array<Array<Array<VirtualNote>>>;

	/**
	 * Initializes the virtual note and sustain buffer.
	**/
	function new(lanes:Int, indexes:Int) {
		this.lanes = lanes;
		notes = [];
		sustains = [];
		noteLength = [];
		sustainLength = [];
		for (lane in 0...lanes) {
			notes[lane] = [];
			sustains[lane] = [];
			noteLength[lane] = [];
			sustainLength[lane] = [];
			for (idx in 0...indexes) {
				notes[lane][idx] = [];
				sustains[lane][idx] = [];
				noteLength[lane][idx] = 0;
				sustainLength[lane][idx] = 0;
			}
		}

		noteCap = [];
		sustainCap = [];
		touchedNoteFlag = [];
		touchedSusFlag = [];
		for (lane in 0...lanes) {
			noteCap[lane] = [];
			sustainCap[lane] = [];
			touchedNoteFlag[lane] = [];
			touchedSusFlag[lane] = [];
			for (idx in 0...indexes) {
				noteCap[lane][idx] = 0;
				sustainCap[lane][idx] = 0;
				touchedNoteFlag[lane][idx] = false;
				touchedSusFlag[lane][idx] = false;
			}
		}

		touchedNoteLane = [];
		touchedNoteIdx = [];
		touchedNoteCount = 0;
		touchedSusLane = [];
		touchedSusIdx = [];
		touchedSusCount = 0;
	}

	// The lane axis of every buffer in here is the note's STORED lane
	// (the strumline id, clamped like the engine routes it) — NOT its
	// notetype. v3.8: this used to be `ref.type`, which keyed two notes
	// with identical properties EXCEPT the lane into the SAME bucket
	// and the ambient-occlusion fold then merged them into one sprite —
	// exactly the "notes left the first lane and went into the second"
	// the paste-to-other-lane gesture surfaced.
	inline function addNote(note:VirtualNote) {
		var ref = note.ref;
		var lane = NoteSystem.clampLane(ref.lane, lanes);
		var idx = ref.index;
		// Guard the index axis the same way the lane is clamped: a corrupted
		// or hand-edited chart can store an index beyond the 10-bit axis the
		// buffer was built with, which would null-deref mid-render (and, before
		// the render loops were made exception-safe, desync the pool's frame
		// counters). A note with a bogus receptor index can never render, so
		// dropping it here is the correct action.
		if (idx < 0 || idx >= notes[lane].length)
			return;
		var arr = notes[lane][idx];
		var len = noteLength[lane][idx];
		if (len == 0) {
			registerTouchedNote(lane, idx);
			touchedNoteFlag[lane][idx] = true;
		}
		if (len == arr.length)
			arr.push(note);
		else
			arr[len] = note;
		len++;
		noteLength[lane][idx] = len;
		if (len > noteCap[lane][idx])
			noteCap[lane][idx] = len;
	}

	/**
	 * @param note The virtual note you want to add.
	**/
	inline function addSustain(sustain:VirtualSustain, note:VirtualNote) {
		var ref = note.ref;
		var lane = NoteSystem.clampLane(ref.lane, lanes);
		var idx = ref.index;
		// Same index-axis guard as addNote (see there).
		if (idx < 0 || idx >= sustains[lane].length)
			return;
		var arr = sustains[lane][idx];
		var len = sustainLength[lane][idx];
		if (len == 0) {
			registerTouchedSustain(lane, idx);
			touchedSusFlag[lane][idx] = true;
		}
		if (len == arr.length)
			arr.push(sustain);
		else
			arr[len] = sustain;
		len++;
		sustainLength[lane][idx] = len;
		if (len > sustainCap[lane][idx])
			sustainCap[lane][idx] = len;
	}

	var lanes(default, null):Int;

	inline function registerTouchedNote(lane:Int, idx:Int) {
		if (touchedNoteCount < touchedNoteLane.length) {
			touchedNoteLane[touchedNoteCount] = lane;
			touchedNoteIdx[touchedNoteCount] = idx;
		} else {
			touchedNoteLane.push(lane);
			touchedNoteIdx.push(idx);
		}
		touchedNoteCount++;
	}

	inline function registerTouchedSustain(lane:Int, idx:Int) {
		if (touchedSusCount < touchedSusLane.length) {
			touchedSusLane[touchedSusCount] = lane;
			touchedSusIdx[touchedSusCount] = idx;
		} else {
			touchedSusLane.push(lane);
			touchedSusIdx.push(idx);
		}
		touchedSusCount++;
	}

	// Nulls every object ref written since the last clear (0...cap) for the
	// (lane,index) pairs touched this frame, then resets lengths. Untouched
	// pairs are already clean — their lengths were zeroed by a previous
	// clear and only addNote/addSustain can raise them again.
	function clear() {
		for (t in 0...touchedNoteCount) {
			var i = touchedNoteLane[t];
			var j = touchedNoteIdx[t];
			var arr = notes[i][j];
			var cap = noteCap[i][j];
			for (k in 0...cap)
				arr[k] = null;
			// The array may be longer than this frame's high-water (an
			// earlier dense section); drop the excess slots now.
			if (arr.length > cap)
				arr.resize(cap);
			noteCap[i][j] = 0;
			noteLength[i][j] = 0;
		}
		touchedNoteCount = 0;

		for (t in 0...touchedSusCount) {
			var i = touchedSusLane[t];
			var j = touchedSusIdx[t];
			var arr = sustains[i][j];
			var cap = sustainCap[i][j];
			for (k in 0...cap)
				arr[k] = null;
			if (arr.length > cap)
				arr.resize(cap);
			sustainCap[i][j] = 0;
			sustainLength[i][j] = 0;
		}
		touchedSusCount = 0;

		// Free the arrays of pairs that were NOT used in the frame just
		// cleared. A dense/spam section leaves high-water arrays in its
		// pairs; after the scroll moves to a sparse section those pairs are
		// never touched again, so without this they (and the GC's scan of
		// them) stay allocated forever. The used pairs keep their arrays:
		// the next frame reuses the same capacity.
		for (lane in 0...lanes) {
			var n = notes[lane].length;
			for (idx in 0...n) {
				if (!touchedNoteFlag[lane][idx] && notes[lane][idx].length > 0)
					notes[lane][idx].resize(0);
				if (!touchedSusFlag[lane][idx] && sustains[lane][idx].length > 0)
					sustains[lane][idx].resize(0);
				touchedNoteFlag[lane][idx] = false;
				touchedSusFlag[lane][idx] = false;
			}
		}
	}
}

/**
 * This object is the POD of the note element. It carries one extra
 * 8-byte renderPos field for the 0.1 ms ghost-overlap row.
 * @since Development
**/
#if cpp
@:unreflective
#end
@:publicFields
@:struct
class VirtualNote {
	// the amount of same notes within a line, combined (8 bytes)
	// note: this is a RENDER-side visual count now — the ambient occlusion
	// folding in NoteSystem.renderVirtualNotes() maintains it; it never
	// touches note callbacks or lua functions anymore.
	var notesInOne:Int64;

	// the initial alpha of the note (8 bytes)
	var initialAlpha:Float;

	// the number of extra notes folded into this head (8 bytes)
	var addedAlpha:Float;

	// How many chart notes this virtual note stands for (>= 1). Set by the
	// spawner AO skipper (one 0.05 ms binary search per group) and by the
	// render's sprite-identity check, which adds it to the head sprite's
	// addedAlpha. It carries the overlap value, so the render never has to
	// fold note by note just to count them.
	var overlapCount:Int;

	// the scale of the note (8 bytes)
	var scale:Float;

	// the refrence to the note (8 bytes) — REAL chart time
	var ref:MetaNote;

	// render-only ghost-overlap row (8 bytes, seconds). Equal to
	// ref.position unless a note tighter than 0.1 ms shares its head's
	// row; judgement still uses ref.position.
	var renderPos:Float;

	// the global index branching down to the note (8 bytes)
	// note: this had to be implemented as a result of a flaw that had to be fixed in the new judgement implementation on the way.
	var globalIndex:Int64;

	// the note diff relative to strum time (4 bytes)
	var diff:Int;

	// the current strum position
	var Sxy:Int;
	var Sx(get, set):Int;
	var Sy(get, set):Int;

	// F2 guard: true while this binding sits on the inactiveVirtualNotes
	// free stack. The pool's slots and free stacks must be mutually
	// exclusive by construction — before this bit, an object could live on
	// a stack AND in a slot at once (edit → recycleWindowRange → seek →
	// reset pushed the same object twice), and two getNote calls could then
	// return the SAME object bound to two different slot keys (aliased
	// rendering + use-after-recycle). Every push goes through
	// NotePool.recycleNoteAt, which refuses duplicates; reset() routes
	// through it too.
	var onFreeStack:Bool = false;

	// helpers (put these where convenient)
	inline static function toSigned16(u:Int):Int {
		var v = u & 0xFFFF;
		// if high bit set, subtract 0x10000 (65536) to sign-extend
		return (v & 0x8000) != 0 ? (v - 0x10000) : v;
	}

	inline static function toUint16(s:Int):Int {
		return s & 0xFFFF;
	}

	inline function get_Sx():Int {
		return toSigned16(Sxy & 0xFFFF);
	}

	inline function set_Sx(value:Int):Int {
		var u = toUint16(value);
		Sxy = (Sxy & 0xFFFF0000) | u;
		return value;
	}

	inline function get_Sy():Int {
		return toSigned16((Sxy >> 16) & 0xFFFF);
	}

	inline function set_Sy(value:Int):Int {
		var u = toUint16(value);
		Sxy = (Sxy & 0x0000FFFF) | (u << 16);
		return value;
	}

	inline function new(diff:Int, Sx:Int, Sy:Int) {
		this.diff = diff;
		this.Sx = Sx;
		this.Sy = Sy;
	}
}

/**
 * This object is a POD of the sustain element. 72-byte class since there's a reference in it.
 * @since Development
**/
#if cpp
@:unreflective
#end
@:publicFields
@:struct
class VirtualSustain {
	// the alpha of sustain (8 bytes)
	var alpha:Float;

	// the scale of the sustain (8 bytes)
	var scale:Float;

	// the speed of the sustain (8 bytes)
	var speed:Float;

	// the duration of the sustain (4 bytes)
	var length:Int;

	// the reference to the sustain (56 bytes)
	var ref:VirtualNote;

	// the rotation of the sustain (8 bytes)
	var r:Float;

	// the note diff relative to strum time (4 bytes)
	var diff:Int;

	// the current strum position
	var Sxy:Int;
	var Sx(get, set):Int;
	var Sy(get, set):Int;

	// helpers (put these where convenient)
	inline static function toSigned16(u:Int):Int {
		var v = u & 0xFFFF;
		// if high bit set, subtract 0x10000 (65536) to sign-extend
		return (v & 0x8000) != 0 ? (v - 0x10000) : v;
	}

	inline static function toUint16(s:Int):Int {
		return s & 0xFFFF;
	}

	inline function get_Sx():Int {
		return toSigned16(Sxy & 0xFFFF);
	}

	inline function set_Sx(value:Int):Int {
		var u = toUint16(value);
		Sxy = (Sxy & 0xFFFF0000) | u;
		return value;
	}

	inline function get_Sy():Int {
		return toSigned16((Sxy >> 16) & 0xFFFF);
	}

	inline function set_Sy(value:Int):Int {
		var u = toUint16(value);
		Sxy = (Sxy & 0x0000FFFF) | (u << 16);
		return value;
	}

	// F2 guard: true while this binding sits on the inactiveVirtualSusses
	// free stack — same construction as VirtualNote.onFreeStack (see there).
	var onFreeStack:Bool = false;

	// size (4 bytes)
	var wh:Int;
	var w(get, set):Int; // width
	var h(get, set):Int; // height

	inline function get_w():Int {
		return toSigned16(wh & 0xFFFF);
	}

	inline function set_w(value:Int):Int {
		var u = toUint16(value);
		wh = (wh & 0xFFFF0000) | u;
		return value;
	}

	inline function get_h():Int {
		return toSigned16((wh >> 16) & 0xFFFF);
	}

	inline function set_h(value:Int):Int {
		var u = toUint16(value);
		wh = (wh & 0x0000FFFF) | (u << 16);
		return value;
	}

	/**
	 * This function anchors the sustain directly to the parent.
	 * `c` = Center
	 * @param cX Center X.
	 * @param cY Center Y.
	 * @param index Index. 
	 */
	inline public function followNote(cX:Int, cY:Int, id:Int) {
		Sx = cX;
		Sy = cY;
	}

	inline function new(Sx:Int, Sy:Int, w:Int, h:Int) {
		this.Sx = Sx;
		this.Sy = Sy;
		this.w = w;
		this.h = h;
	}
}
