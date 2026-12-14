package underlying.data.gameplay;

/**
 * The running accuracy of one playthrough.
 *
 * The counters are kept as INT64, not Int128: the 128-bit abstract is
 * backed by a heap object, so every add/multiply on the note-hit path
 * allocated a handful of temporaries and thrashed the GC on dense
 * charts. The two values here fit 64 bits by a wide margin:
 *
 *   earned — accuracy * 10000 * 10000 per note (so 1e8 for a Sick)
 *   total  — 10000 per judged note
 *
 * even 2 million notes stay at earned ~2e14 and total ~2e10.
 *
 * left/right still expose the Int128 pair Lua reads
 * (totalNotesHit / totalPlayed), converted only when that script
 * variable is marshalled.
 * @since Development
 **/
@:publicFields
class Accuracy {
	/** Earned weight: accuracy * 10000 * 10000 per hit note. */
	var earned(default, null):Int64 = 0;

	/** Judged weight: 10000 per hit or missed note. */
	var total(default, null):Int64 = 0;

	var left(get, never):Int128;

	inline function get_left():Int128 {
		return Int128.ofInt64(earned);
	}

	var right(get, never):Int128;

	inline function get_right():Int128 {
		return Int128.ofInt64(total);
	}

	/**
	 * Adds one judged HIT: its precomputed earned weight and the note
	 * weight. `earnedDelta` is built once per rating row in PlayField,
	 * not per note.
	**/
	inline function addScored(earnedDelta:Int64, weight:Int64) {
		earned += earnedDelta;
		total += weight;
	}

	/** Adds one judged MISS: only the note weight grows. */
	inline function addMissed(weight:Int64) {
		total += weight;
	}

	/** Back to zero — a fresh playthrough on the same object. */
	function reset() {
		earned = 0;
		total = 0;
	}

	function new() {}

	function toString():String {
		var denominator = total == 0 ? Int64.ofInt(10000) : total;
		var calc = Int64.div(earned, denominator);

		var str = Int64.toStr(calc);
		if (str.length < 3) str = StringTools.lpad(str, "0", 3); // ensure at least 3 digits

		var firstHalf = str.substr(0, str.length - 2);
		var secondHalf = str.substr(str.length - 2, 2);

		return '${firstHalf.length == 0 ? "0" : firstHalf}.${secondHalf}%';
	}
}
