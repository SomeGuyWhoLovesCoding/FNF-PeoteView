package underlying.data.chart;

@:publicFields
abstract MetaNote(MetaNoteImpl) from MetaNoteImpl to MetaNoteImpl {

	inline function new(position:Float, duration:Float, index:Int, type:Int, lane:Int = -1) {
		this = new MetaNoteImpl(position, duration, File.packNoteKind(index, type, lane));
	}

	inline function setFields(newPos:Float, newDur:Float, newKind:Int64) {
		this.pos = newPos;
		this.dur = newDur;
		this.kind = newKind;
	}

	inline static function sameNote(a:MetaNote, b:MetaNote):Bool {
		return File.noteFieldsEqual(a.position, a.duration, a.kindWord, b.position, b.duration, b.kindWord);
	}

	inline static function sameFields(a:MetaNote, pos:Float, dur:Float, idx:Int, typ:Int, lane:Int):Bool {
		return File.noteFieldsEqual(a.position, a.duration, a.kindWord, pos, dur, File.packNoteKind(idx, typ, lane));
	}

	var kindWord(get, never):Int64;

	inline function get_kindWord():Int64 {
		return this.kind;
	}

	var position(get, never):Float;
	var duration(get, never):Float;
	var index(get, never):Int;
	var type(get, never):Int;
	var lane(get, never):Int;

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

	inline static function kindIndex(kind:Int64):Int {
		return File.kindIndex(kind);
	}

	inline static function kindType(kind:Int64):Int {
		return File.kindType(kind);
	}

	inline static function kindLane(kind:Int64):Int {
		return File.kindLane(kind);
	}

	static var MS_PER_SECOND:Float = 1000.0;

	inline static function floatToMetaNotePosition(f:Float):Float {
		return File.msToNotePosition(f);
	}

	inline static function metaNotePositionToSongTime(pos:Float):Float {
		return File.notePositionToMs(pos);
	}

	inline static function intToMetaNoteDuration(i:Float):Float {
		return File.msToNoteDuration(i);
	}

	inline static function floatDurationToInt(i:Float):Float {
		return File.noteDurationToMs(i);
	}
}

#if cpp
@:unreflective
#end
@:struct
class MetaNoteImpl {
	public var pos:Float;
	public var dur:Float;
	public var kind:Int64;

	public inline function new(pos, dur, kind) {
		this.pos = pos;
		this.dur = dur;
		this.kind = kind;
	}
}
