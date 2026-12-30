package underlying.rhythm;

@:publicFields
class NoteVB {
	var noteLength(default, null):Array<Array<Int>>;

	var sustainLength(default, null):Array<Array<Int>>;

	var noteCap(default, null):Array<Array<Int>>;
	var sustainCap(default, null):Array<Array<Int>>;

	var touchedNoteLane:Array<Int>;
	var touchedNoteIdx:Array<Int>;
	var touchedNoteCount:Int;
	var touchedSusLane:Array<Int>;
	var touchedSusIdx:Array<Int>;
	var touchedSusCount:Int;

	var touchedNoteFlag:Array<Array<Bool>>;
	var touchedSusFlag:Array<Array<Bool>>;

	var sustains(default, null):Array<Array<Array<VirtualSustain>>>;

	var notes(default, null):Array<Array<Array<VirtualNote>>>;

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

	inline function addNote(note:VirtualNote) {
		var ref = note.ref;
		var lane = NoteSystem.clampLane(ref.lane, lanes);
		var idx = ref.index;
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

	inline function addSustain(sustain:VirtualSustain, note:VirtualNote) {
		var ref = note.ref;
		var lane = NoteSystem.clampLane(ref.lane, lanes);
		var idx = ref.index;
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

	function clear() {
		for (t in 0...touchedNoteCount) {
			var i = touchedNoteLane[t];
			var j = touchedNoteIdx[t];
			var arr = notes[i][j];
			var cap = noteCap[i][j];
			for (k in 0...cap)
				arr[k] = null;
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

#if cpp
@:unreflective
#end
@:publicFields
@:struct
class VirtualNote {
	var notesInOne:Int64;

	var initialAlpha:Float;

	var addedAlpha:Float;

	var scale:Float;

	var ref:MetaNote;

	var renderPos:Float;

	var globalIndex:Int64;

	var diff:Int;

	var Sxy:Int;
	var Sx(get, set):Int;
	var Sy(get, set):Int;

	var onFreeStack:Bool = false;

	var poolStamp:Int = 0;

	inline static function toSigned16(u:Int):Int {
		var v = u & 0xFFFF;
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

#if cpp
@:unreflective
#end
@:publicFields
@:struct
class VirtualSustain {
	var alpha:Float;

	var scale:Float;

	var speed:Float;

	var length:Int;

	var ref:VirtualNote;

	var r:Float;

	var diff:Int;

	var Sxy:Int;
	var Sx(get, set):Int;
	var Sy(get, set):Int;

	inline static function toSigned16(u:Int):Int {
		var v = u & 0xFFFF;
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

	var onFreeStack:Bool = false;

	var poolStamp:Int = 0;

	var wh:Int;
	var w(get, set):Int;
	var h(get, set):Int;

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
