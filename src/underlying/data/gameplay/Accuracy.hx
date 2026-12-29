package underlying.data.gameplay;

/**
 * The running accuracy of one playthrough.
 *
 * The counters are kept as Int128 so they can hold counts far past 2^64:
 *
 *   earned — accuracy * 10000 * 10000 per note (so 1e8 for a Sick)
 *   total  — 10000 per judged note
 *
 * left/right expose the same Int128 pair Lua reads
 * (totalNotesHit / totalPlayed); Lua numbers are downconverted only when
 * those script variables are marshalled.
 * @since Development
 **/
@:publicFields
class Accuracy {
	/** Earned weight: accuracy * 10000 * 10000 per hit note. */
	var earned(default, null):Int128 = 0;

	/** Judged weight: 10000 per hit or missed note. */
	var total(default, null):Int128 = 0;

	var left(get, never):Int128;

	inline function get_left():Int128 {
		return earned;
	}

	var right(get, never):Int128;

	inline function get_right():Int128 {
		return total;
	}

	/**
	 * Adds one judged HIT: its precomputed earned weight and the note
	 * weight. `earnedDelta` is built once per rating row in PlayField,
	 * not per note.
	**/
	inline function addScored(earnedDelta:Int128, weight:Int128) {
		earned += earnedDelta;
		total += weight;
	}

	/** Adds one judged MISS: only the note weight grows. */
	inline function addMissed(weight:Int128) {
		total += weight;
	}

	/** Back to zero — a fresh playthrough on the same object. */
	function reset() {
		earned = 0;
		total = 0;
	}

	function new() {}

	function toString():String {
		var denominator = Int128.isZero(total) ? Int128.ofInt(10000) : total;
		var calc = Int128.div(earned, denominator);

		var str = Int128.toStr(calc);
		if (str.length < 3) str = StringTools.lpad(str, "0", 3); // ensure at least 3 digits

		var firstHalf = str.substr(0, str.length - 2);
		var secondHalf = str.substr(str.length - 2, 2);

		return '${firstHalf.length == 0 ? "0" : firstHalf}.${secondHalf}%';
	}
}
