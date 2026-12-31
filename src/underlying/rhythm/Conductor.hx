package underlying.rhythm;

import lime.app.Event;

@:publicFields
class Conductor
{
	var onStep:Event<Float->Void> = new Event<Float->Void>();

	var onBeat:Event<Float->Void> = new Event<Float->Void>();

	var onBeatUnoffsetted:Event<Float->Void> = new Event<Float->Void>();

	var onMeasure:Event<Float->Void> = new Event<Float->Void>();

	var stepCrochet(default, null):Float = 150;

	var crochet(default, null):Float = 600;

	var measureCrochet(default, null):Float = 2400;

	var bpm(default, null):Float = 100;

	var active:Bool;

	var time(default, set):Float = 0;

	function set_time(value:Float):Float
	{
		time = value;

		var calc = (time + offset) - offsetTime;
		var calcUnoffsetted = time - offsetTime;
		_stepTracker = Math.ffloor(stepOffset + calc / stepCrochet);
		_beatTracker = Math.ffloor(beatOffset + calc / crochet);
		_beatTrackerUnoffsetted = Math.ffloor(beatOffset + calcUnoffsetted / crochet);
		_measureTracker = Math.ffloor(measureOffset + calc / measureCrochet);

		if (active) {
			if (curStep != _stepTracker)
			{
				curStep = _stepTracker;
				onStep.dispatch(curStep);
			}

			if (curBeat != _beatTracker)
			{
				curBeat = _beatTracker;
				onBeat.dispatch(curBeat);
			}

			if (curBeatUnoffsetted != _beatTrackerUnoffsetted) {
				curBeatUnoffsetted = _beatTrackerUnoffsetted;
				onBeatUnoffsetted.dispatch(curBeatUnoffsetted);
			}

			if (curMeasure != _measureTracker)
			{
				curMeasure = _measureTracker;
				onMeasure.dispatch(curMeasure);
			}
		} else {
			curStep = _stepTracker;
			curBeat = _beatTracker;
			curBeatUnoffsetted = _beatTrackerUnoffsetted;
			curMeasure = _measureTracker;
		}

		return value;
	}

	var curStep(default, null):Float = 0;

	var curBeat(default, null):Float = 0;

	var curBeatUnoffsetted(default, null):Float = 0;

	var curMeasure(default, null):Float = 0;

	var offset:Float = 0;

	private var _stepTracker(default, null):Float = 0;
	private var _beatTracker(default, null):Float = 0;
	private var _beatTrackerUnoffsetted(default, null):Float = 0;
	private var _measureTracker(default, null):Float = 0;

	private var stepOffset(default, null):Float = 0;
	private var beatOffset(default, null):Float = 0;
	private var measureOffset(default, null):Float = 0;

	private var offsetTime(default, null):Float = 0;

	var numerator:Float = 4;

	var denominator:Float = 4;

	inline function changeBpmAt(position:Float, newBpm:Float = 0, newNumerator:Float = 4, newDenominator:Float = 4):Void
	{
		var calc = (position - offsetTime);
		stepOffset += calc / stepCrochet;
		beatOffset += calc / crochet;
		measureOffset += calc / measureCrochet;
		offsetTime = position;

		if (newBpm > 0) {
			bpm = newBpm;
			stepCrochet = (15000 / bpm);
		}

		crochet = stepCrochet * newNumerator;
		measureCrochet = crochet * newDenominator;

		numerator = newNumerator;
		denominator = newDenominator;
	}

	/**
		Resets the conductor to a clean base tempo and time signature.
		Used before replaying BPM / time signature events on a seek or edit.
	**/
	function resetToBase(baseBpm:Float, baseNumerator:Float, baseDenominator:Float):Void
	{
		if (baseBpm <= 0)
			baseBpm = 100;
		if (baseNumerator <= 0)
			baseNumerator = 4;
		if (baseDenominator <= 0)
			baseDenominator = 4;
		stepOffset = beatOffset = measureOffset = offsetTime = 0.0;
		bpm = baseBpm;
		stepCrochet = 15000 / bpm;
		numerator = baseNumerator;
		denominator = baseDenominator;
		crochet = stepCrochet * numerator;
		measureCrochet = crochet * denominator;
		recomputeTrackers();
	}

	/** Changes only the BPM from `position` on, keeping the time signature. **/
	function bpmChangeAt(position:Float, newBpm:Float):Void
	{
		if (newBpm <= 0)
			return;
		changeBpmAt(position, newBpm, numerator, denominator);
	}

	/** Changes only the time signature from `position` on, keeping the BPM. **/
	function timeSigChangeAt(position:Float, newNumerator:Float, newDenominator:Float):Void
	{
		if (newNumerator <= 0 || newDenominator <= 0)
			return;
		changeBpmAt(position, 0, newNumerator, newDenominator);
	}

	function recomputeTrackers():Void
	{
		var calc = (time + offset) - offsetTime;
		var calcUnoffsetted = time - offsetTime;
		_stepTracker = Math.ffloor(stepOffset + calc / stepCrochet);
		_beatTracker = Math.ffloor(beatOffset + calc / crochet);
		_beatTrackerUnoffsetted = Math.ffloor(beatOffset + calcUnoffsetted / crochet);
		_measureTracker = Math.ffloor(measureOffset + calc / measureCrochet);
		curStep = _stepTracker;
		curBeat = _beatTracker;
		curBeatUnoffsetted = _beatTrackerUnoffsetted;
		curMeasure = _measureTracker;
	}

	inline function stepAt(songTime:Float):Float
	{
		var calc = (songTime + offset) - offsetTime;
		return stepOffset + calc / stepCrochet;
	}

	inline function beatAt(songTime:Float):Float
	{
		var calc = (songTime + offset) - offsetTime;
		return beatOffset + calc / crochet;
	}

	inline function stepTime(step:Float):Float
	{
		return offsetTime - offset + (step - stepOffset) * stepCrochet;
	}

	inline function reset():Void
	{
		stepOffset = beatOffset = measureOffset = offsetTime = time = 0.0;
		changeBpmAt(0);
	}

	inline function new(initialBpm:Float = 100, initialNumerator:Float = 4, initialDenominator:Float = 4):Void
	{
		changeBpmAt(0, initialBpm, initialNumerator, initialDenominator);
		active = true;
	}
}