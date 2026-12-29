package underlying.rhythm;

@:publicFields
class JudgementSystem {
	var words(default, null):Array<Array<Int>>;

	var laneCount(default, null):Int;

	var indexCapacity(default, null):Int;

	static var BITS_PER_WORD = 32;

	function new(lanes:Int = 0, indexes:Int = 0) {
		words = [];
		laneCount = 0;
		indexCapacity = 0;
		ensureCapacity(lanes, indexes);
	}

	inline static function wordsFor(indexes:Int):Int {
		return (indexes + 31) >> 5;
	}

	function ensureCapacity(lanes:Int, indexes:Int) {
		if (lanes < laneCount)
			lanes = laneCount;
		var wordsNeeded = wordsFor(indexes);
		if (wordsNeeded < wordsFor(indexCapacity))
			wordsNeeded = wordsFor(indexCapacity);

		for (lane in laneCount...lanes)
			words.push(wordsNeeded > 0 ? [for (_ in 0...wordsNeeded) 0] : []);

		for (lane in 0...lanes) {
			var row = words[lane];
			for (w in row.length...wordsNeeded)
				row.push(0);
		}

		laneCount = lanes;
		var capacity = wordsNeeded * BITS_PER_WORD;
		if (capacity > indexCapacity)
			indexCapacity = capacity;
	}


	inline function isJudged(lane:Int, index:Int64):Bool {
		if (index < 0)
			return false;
		var i = Int64.toInt(index);
		if (lane < 0 || lane >= laneCount || i >= indexCapacity)
			return false;
		return (words[lane][i >> 5] & (1 << (i & 31))) != 0;
	}

	inline function setJudged(lane:Int, index:Int64):Void {
		if (index < 0)
			return;
		var i = Int64.toInt(index);
		if (lane < 0 || lane >= laneCount || i >= indexCapacity)
			return;
		words[lane][i >> 5] |= (1 << (i & 31));
	}

	inline function clearJudged(lane:Int, index:Int64):Void {
		if (index < 0)
			return;
		var i = Int64.toInt(index);
		if (lane < 0 || lane >= laneCount || i >= indexCapacity)
			return;
		words[lane][i >> 5] &= ~(1 << (i & 31));
	}


	inline static function wordMask(fromBit:Int, toBit:Int):Int {
		var count = toBit - fromBit + 1;
		if (count >= 32)
			return -1;
		return ((1 << count) - 1) << fromBit;
	}

	function registerRange(lane:Int, fromIndex:Int64, toIndex:Int64) {
		if (lane < 0 || lane >= laneCount)
			return;
		if (fromIndex > toIndex)
			return;
		var from = fromIndex < 0 ? 0 : Int64.toInt(fromIndex);
		var to = Int64.toInt(toIndex);
		if (to >= indexCapacity)
			to = indexCapacity - 1;
		if (from > to || from >= indexCapacity)
			return;

		var row = words[lane];
		var firstWord = from >> 5;
		var lastWord = to >> 5;
		if (firstWord == lastWord) {
			row[firstWord] |= wordMask(from & 31, to & 31);
		} else {
			row[firstWord] |= wordMask(from & 31, 31);
			var w = firstWord + 1;
			while (w < lastWord) {
				row[w] = -1;
				++w;
			}
			row[lastWord] |= wordMask(0, to & 31);
		}
	}

	function clearRange(lane:Int, fromIndex:Int64, toIndex:Int64) {
		if (lane < 0 || lane >= laneCount)
			return;
		if (fromIndex > toIndex)
			return;
		var from = fromIndex < 0 ? 0 : Int64.toInt(fromIndex);
		var to = Int64.toInt(toIndex);
		if (to >= indexCapacity)
			to = indexCapacity - 1;
		if (from > to || from >= indexCapacity)
			return;

		var row = words[lane];
		var firstWord = from >> 5;
		var lastWord = to >> 5;
		if (firstWord == lastWord) {
			row[firstWord] &= ~wordMask(from & 31, to & 31);
		} else {
			row[firstWord] &= ~wordMask(from & 31, 31);
			var w = firstWord + 1;
			while (w < lastWord) {
				row[w] = 0;
				++w;
			}
			row[lastWord] &= ~wordMask(0, to & 31);
		}
	}

	function reset() {
		for (lane in 0...laneCount) {
			var row = words[lane];
			for (w in 0...row.length)
				row[w] = 0;
		}
	}


	function getNotesFromRange(lane:Int, index:Int, fromIndex:Int64, toIndex:Int64, out:Array<Int64>):Int {
		if (out == null)
			return 0;
		var appended = 0;
		var len = File.getLength();
		if (len <= 0)
			return 0;
		var noteCount = Int128.toInt64(len);

		var i = fromIndex;
		while (i <= toIndex) {
			if (i < 0) {
				i = i + 1;
				continue;
			}
			if (i >= noteCount)
				break;
			var n = File.getNote(i);
			if (NoteSystem.clampLane(n.lane, laneCount) == lane && n.index == index) {
				out.push(i);
				++appended;
			}
			i = i + 1;
		}
		return appended;
	}


	function judgeRangeHit(lane:Int, index:Int, head:Int64, tail:Int64):Int {
		return judgeRange(lane, index, head, tail, false);
	}

	function judgeRangeMiss(lane:Int, index:Int, head:Int64, tail:Int64):Int {
		return judgeRange(lane, index, head, tail, true);
	}

	function judgeRange(lane:Int, index:Int, head:Int64, tail:Int64, missed:Bool):Int {
		if (tail < head)
			tail = head;

		var members:Array<Int64> = [];
		var count = getNotesFromRange(lane, index, head, tail, members);
		if (count == 0) {
			File.setHitFlag(head, missed);
			setJudged(lane, head);
			return 1;
		}

		var haveRun = false;
		var runStart:Int64 = 0;
		var prev:Int64 = 0;
		for (m in members) {
			File.setHitFlag(m, missed);
			if (!haveRun) {
				runStart = m;
				haveRun = true;
			} else if (m != prev + 1) {
				registerRange(lane, runStart, prev);
				runStart = m;
			}
			prev = m;
		}
		if (haveRun)
			registerRange(lane, runStart, prev);

		return count;
	}
}
