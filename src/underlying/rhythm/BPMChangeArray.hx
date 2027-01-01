package underlying.rhythm;

/**
	A complete BPM change map for a song.

	It stores raw change entries (BPM and/or time signature at a song position)
	and rebuilds a sorted list of tempo segments. Each segment keeps the running
	step / beat / measure coordinate at its start, so the map can convert in both
	directions across ANY number of BPM and time signature changes:

	  time  -> step / beat / measure coordinate
	  step / beat / measure -> time

	All times are in milliseconds. `offset` is applied by the caller (Conductor),
	not stored here.
**/
@:publicFields
class BPMChangeArray {
	static inline var EPS:Float = 0.0005;

	/** Base tempo used before the first entry. **/
	var baseBpm:Float;
	var baseNumerator:Float;
	var baseDenominator:Float;

	/** Raw change entries, sorted by time. A value <= 0 keeps the previous one. **/
	var entries:Array<BPMChangeEntry> = [];

	/** Rebuilt tempo segments, sorted by time (the first one is always at time 0). **/
	var points:Array<BPMChangePoint> = [];

	/** Bumped every time the map is rebuilt; useful for render caches. **/
	var version:Int = 0;

	function new(baseBpm:Float = 100, baseNumerator:Float = 4, baseDenominator:Float = 4) {
		this.baseBpm = baseBpm > 0 ? baseBpm : 100;
		this.baseNumerator = baseNumerator > 0 ? baseNumerator : 4;
		this.baseDenominator = baseDenominator > 0 ? baseDenominator : 4;
		rebuild();
	}

	function entryCount():Int {
		return entries.length;
	}

	function pointCount():Int {
		return points.length;
	}

	/** Sets the base tempo/signature and removes every entry. **/
	function setBase(bpm:Float, numerator:Float = 4, denominator:Float = 4):Void {
		if (bpm > 0)
			baseBpm = bpm;
		if (numerator > 0)
			baseNumerator = numerator;
		if (denominator > 0)
			baseDenominator = denominator;
		entries = [];
		rebuild();
	}

	/** Adds or merges a change at `time`. Pass 0 for a field to keep it unchanged. **/
	function add(time:Float, bpm:Float = 0, numerator:Float = 0, denominator:Float = 0):BPMChangeEntry {
		if (time < 0)
			time = 0;
		var entry:BPMChangeEntry = null;
		for (e in entries) {
			if (Math.abs(e.time - time) <= EPS) {
				entry = e;
				break;
			}
		}
		if (entry == null) {
			entry = {time: time, bpm: 0, numerator: 0, denominator: 0};
			entries.push(entry);
		}
		if (bpm > 0)
			entry.bpm = bpm;
		if (numerator > 0)
			entry.numerator = numerator;
		if (denominator > 0)
			entry.denominator = denominator;
		// An entry that changes nothing is useless.
		if (entry.bpm <= 0 && entry.numerator <= 0 && entry.denominator <= 0) {
			entries.remove(entry);
		}
		entries.sort(function(a, b) {
			if (a.time < b.time) return -1;
			if (a.time > b.time) return 1;
			return 0;
		});
		rebuild();
		return entry;
	}

	function addBpm(time:Float, bpm:Float):BPMChangeEntry {
		return add(time, bpm, 0, 0);
	}

	function addTimeSig(time:Float, numerator:Float, denominator:Float):BPMChangeEntry {
		return add(time, 0, numerator, denominator);
	}

	/** True when an entry exists at `time` (within `tolerance` ms). **/
	function hasEntryAt(time:Float, tolerance:Float = EPS):Bool {
		for (e in entries) {
			if (Math.abs(e.time - time) <= tolerance)
				return true;
		}
		return false;
	}

	/** Index of the entry at `time`, or -1. **/
	function indexOfTime(time:Float, tolerance:Float = EPS):Int {
		for (i in 0...entries.length) {
			if (Math.abs(entries[i].time - time) <= tolerance)
				return i;
		}
		return -1;
	}

	function removeIndex(index:Int):Bool {
		if (index < 0 || index >= entries.length)
			return false;
		entries.splice(index, 1);
		rebuild();
		return true;
	}

	/** Removes the entry at `time` (within `tolerance` ms). **/
	function removeAtTime(time:Float, tolerance:Float = EPS):Bool {
		var idx = indexOfTime(time, tolerance);
		if (idx < 0)
			return false;
		return removeIndex(idx);
	}

	/** Parses one event object and adds it when it is a BPM / time signature event. **/
	function addEvent(evName:String, value1:String, value2:String, evTime:Float):Bool {
		var name = evName != null ? StringTools.trim(evName).toLowerCase() : "";
		var time = evTime < 0 ? 0 : evTime;
		if (isBpmEventName(name)) {
			var bpmVal = parseFirstFloat(value1);
			if (bpmVal != null && bpmVal > 0) {
				// Value 2 = time in seconds until the new BPM starts (empty or 0 = at once).
				var transition = parseFirstFloat(value2);
				var delay = transition != null && transition > 0 ? transition * 1000.0 : 0;
				add(time + delay, bpmVal, 0, 0);
				return true;
			}
		} else if (isTimeSigEventName(name)) {
			var sig = parseTimeSig(value1, value2);
			if (sig != null) {
				add(time, 0, sig[0], sig[1]);
				return true;
			}
		}
		return false;
	}

	/** Rebuilds every tempo segment from the base values and the entries. **/
	function rebuild():Void {
		entries.sort(function(a, b) {
			if (a.time < b.time) return -1;
			if (a.time > b.time) return 1;
			return 0;
		});

		points = [];
		var basePoint:BPMChangePoint = makePoint(0, baseBpm, baseNumerator, baseDenominator, 0, 0, 0);
		points.push(basePoint);

		var prev = basePoint;
		for (entry in entries) {
			var t = entry.time < 0 ? 0 : entry.time;
			if (t <= EPS) {
				// Change at the very start: update the base point in place.
				var bpm = entry.bpm > 0 ? entry.bpm : basePoint.bpm;
				var num = entry.numerator > 0 ? entry.numerator : basePoint.numerator;
				var den = entry.denominator > 0 ? entry.denominator : basePoint.denominator;
				var p = makePoint(0, bpm, num, den, 0, 0, 0);
				points[0] = p;
				basePoint = p;
				prev = p;
				continue;
			}
			var dt = t - prev.time;
			var step = prev.step + dt / prev.stepCrochet;
			var beat = prev.beat + dt / prev.crochet;
			var measure = prev.measure + dt / prev.measureCrochet;
			var bpm = entry.bpm > 0 ? entry.bpm : prev.bpm;
			var num = entry.numerator > 0 ? entry.numerator : prev.numerator;
			var den = entry.denominator > 0 ? entry.denominator : prev.denominator;
			var p = makePoint(t, bpm, num, den, step, beat, measure);
			points.push(p);
			prev = p;
		}
		version++;
	}

	static function makePoint(time:Float, bpm:Float, numerator:Float, denominator:Float, step:Float, beat:Float, measure:Float):BPMChangePoint {
		if (bpm <= 0)
			bpm = 100;
		if (numerator <= 0)
			numerator = 4;
		if (denominator <= 0)
			denominator = 4;
		var stepCrochet = 15000 / bpm;
		// Denominator is the note value of one beat: 4 = quarter = 4 steps.
		var stepsPerBeat = 16 / denominator;
		var crochet = stepCrochet * stepsPerBeat;
		var measureCrochet = crochet * numerator;
		return {
			time: time,
			bpm: bpm,
			stepCrochet: stepCrochet,
			crochet: crochet,
			measureCrochet: measureCrochet,
			numerator: numerator,
			denominator: denominator,
			step: step,
			beat: beat,
			measure: measure
		};
	}

	/** Index of the segment active at `time` (last point with point.time <= time). **/
	function pointIndexAtTime(time:Float):Int {
		var lo = 0;
		var hi = points.length - 1;
		var best = 0;
		while (lo <= hi) {
			var mid = (lo + hi) >> 1;
			if (points[mid].time <= time) {
				best = mid;
				lo = mid + 1;
			} else {
				hi = mid - 1;
			}
		}
		return best;
	}

	function pointAt(time:Float):BPMChangePoint {
		return points[pointIndexAtTime(time)];
	}

	function bpmAt(time:Float):Float {
		return pointAt(time).bpm;
	}

	function stepCrochetAt(time:Float):Float {
		return pointAt(time).stepCrochet;
	}

	function crochetAt(time:Float):Float {
		return pointAt(time).crochet;
	}

	function measureCrochetAt(time:Float):Float {
		return pointAt(time).measureCrochet;
	}

	function timeSigAt(time:Float):Array<Float> {
		var p = pointAt(time);
		return [p.numerator, p.denominator];
	}

	/** Step coordinate (4 steps per beat at 4/4) at `time`. **/
	function stepAt(time:Float):Float {
		var p = pointAt(time);
		return p.step + (time - p.time) / p.stepCrochet;
	}

	/** Beat coordinate at `time`. **/
	function beatAt(time:Float):Float {
		var p = pointAt(time);
		return p.beat + (time - p.time) / p.crochet;
	}

	/** Measure coordinate at `time`. **/
	function measureAt(time:Float):Float {
		var p = pointAt(time);
		return p.measure + (time - p.time) / p.measureCrochet;
	}

	/** Time of a step coordinate. **/
	function stepTime(step:Float):Float {
		var p = pointByStep(step);
		return p.time + (step - p.step) * p.stepCrochet;
	}

	/** Time of a beat coordinate. **/
	function beatTime(beat:Float):Float {
		var p = pointByBeat(beat);
		return p.time + (beat - p.beat) * p.crochet;
	}

	/** Time of a measure coordinate. **/
	function measureTime(measure:Float):Float {
		var p = pointByMeasure(measure);
		return p.time + (measure - p.measure) * p.measureCrochet;
	}

	function pointByStep(step:Float):BPMChangePoint {
		var lo = 0;
		var hi = points.length - 1;
		var best = 0;
		while (lo <= hi) {
			var mid = (lo + hi) >> 1;
			if (points[mid].step <= step + EPS) {
				best = mid;
				lo = mid + 1;
			} else {
				hi = mid - 1;
			}
		}
		return points[best];
	}

	function pointByBeat(beat:Float):BPMChangePoint {
		var lo = 0;
		var hi = points.length - 1;
		var best = 0;
		while (lo <= hi) {
			var mid = (lo + hi) >> 1;
			if (points[mid].beat <= beat + EPS) {
				best = mid;
				lo = mid + 1;
			} else {
				hi = mid - 1;
			}
		}
		return points[best];
	}

	function pointByMeasure(measure:Float):BPMChangePoint {
		var lo = 0;
		var hi = points.length - 1;
		var best = 0;
		while (lo <= hi) {
			var mid = (lo + hi) >> 1;
			if (points[mid].measure <= measure + EPS) {
				best = mid;
				lo = mid + 1;
			} else {
				hi = mid - 1;
			}
		}
		return points[best];
	}

	// -------------------------------------------------------------------
	// Event-name helpers (shared by the event system and the editor)
	// -------------------------------------------------------------------

	static function isBpmEventName(name:String):Bool {
		return name == "bpm change" || name == "change bpm" || name == "bpm" || name == "bpm change event" || name == "bpmevent";
	}

	static function isTimeSigEventName(name:String):Bool {
		return name == "time signature" || name == "time signature change" || name == "change time signature" || name == "sig" || name == "timesig" || name == "timesignature";
	}

	static function parseFirstFloat(value:String):Null<Float> {
		if (value == null)
			return null;
		var trimmed = StringTools.trim(value);
		if (trimmed == "")
			return null;
		var token = trimmed.split(" ")[0].split(",")[0];
		var v = Std.parseFloat(token);
		if (Math.isNaN(v))
			return null;
		return v;
	}

	static function parseTimeSig(value1:String, value2:String):Null<Array<Float>> {
		if (value1 != null) {
			var trimmed = StringTools.trim(value1);
			var slash = trimmed.indexOf("/");
			if (slash > 0) {
				var token = trimmed.split(" ")[0];
				slash = token.indexOf("/");
				if (slash > 0) {
					var n = Std.parseFloat(token.substring(0, slash));
					var d = Std.parseFloat(token.substring(slash + 1));
					if (!Math.isNaN(n) && !Math.isNaN(d) && n > 0 && d > 0)
						return [n, d];
				}
			}
			var nOnly = parseFirstFloat(value1);
			var dOnly = parseFirstFloat(value2);
			if (nOnly != null && dOnly != null && nOnly > 0 && dOnly > 0)
				return [nOnly, dOnly];
		}
		return null;
	}
}

typedef BPMChangeEntry = {
	var time:Float;
	var bpm:Float;
	var numerator:Float;
	var denominator:Float;
}

typedef BPMChangePoint = {
	var time:Float;
	var bpm:Float;
	var stepCrochet:Float;
	var crochet:Float;
	var measureCrochet:Float;
	var numerator:Float;
	var denominator:Float;
	var step:Float;
	var beat:Float;
	var measure:Float;
}
