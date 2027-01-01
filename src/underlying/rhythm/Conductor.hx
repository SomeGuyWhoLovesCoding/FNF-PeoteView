package underlying.rhythm;

import lime.app.Event;

@:publicFields
class Conductor
{
	var onStep:Event<Float->Void> = new Event<Float->Void>();

	var onBeat:Event<Float->Void> = new Event<Float->Void>();

	var onBeatUnoffsetted:Event<Float->Void> = new Event<Float->Void>();

	var onMeasure:Event<Float->Void> = new Event<Float->Void>();

	/** The complete BPM / time signature change map of the song. **/
	var bpmChanges(default, null):BPMChangeArray;

	var stepCrochet(default, null):Float = 150;

	var crochet(default, null):Float = 600;

	var measureCrochet(default, null):Float = 2400;

	var bpm(default, null):Float = 100;

	var active:Bool;

	var time(default, set):Float = 0;

	function set_time(value:Float):Float
	{
		time = value;
		updateCurrentValues(time + offset);
		computeTrackers();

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

	var numerator:Float = 4;

	var denominator:Float = 4;

	/** Reads the active tempo/signature values for the given map time. **/
	function updateCurrentValues(mapTime:Float):Void
	{
		if (bpmChanges == null || bpmChanges.pointCount() == 0)
			return;
		var p = bpmChanges.pointAt(mapTime);
		bpm = p.bpm;
		stepCrochet = p.stepCrochet;
		crochet = p.crochet;
		measureCrochet = p.measureCrochet;
		numerator = p.numerator;
		denominator = p.denominator;
	}

	function computeTrackers():Void
	{
		if (bpmChanges == null)
			return;
		var t = time + offset;
		_stepTracker = Math.ffloor(bpmChanges.stepAt(t));
		_beatTracker = Math.ffloor(bpmChanges.beatAt(t));
		_beatTrackerUnoffsetted = Math.ffloor(bpmChanges.beatAt(time));
		_measureTracker = Math.ffloor(bpmChanges.measureAt(t));
	}

	inline function changeBpmAt(position:Float, newBpm:Float = 0, newNumerator:Float = 4, newDenominator:Float = 4):Void
	{
		var num = newNumerator > 0 ? newNumerator : 4;
		var den = newDenominator > 0 ? newDenominator : 4;
		bpmChanges.add(position, newBpm > 0 ? newBpm : 0, num, den);
		updateCurrentValues(time + offset);
		recomputeTrackers();
	}

	/**
		Resets the conductor to a clean base tempo and time signature and drops
		every BPM / time signature change.
	**/
	function resetToBase(baseBpm:Float, baseNumerator:Float, baseDenominator:Float):Void
	{
		if (baseBpm <= 0)
			baseBpm = 100;
		if (baseNumerator <= 0)
			baseNumerator = 4;
		if (baseDenominator <= 0)
			baseDenominator = 4;
		bpmChanges.setBase(baseBpm, baseNumerator, baseDenominator);
		updateCurrentValues(time + offset);
		recomputeTrackers();
	}

	/** Changes only the BPM from `position` on, keeping the time signature. **/
	function bpmChangeAt(position:Float, newBpm:Float):Void
	{
		if (newBpm <= 0)
			return;
		bpmChanges.addBpm(position, newBpm);
		updateCurrentValues(time + offset);
		recomputeTrackers();
	}

	/** Changes only the time signature from `position` on, keeping the BPM. **/
	function timeSigChangeAt(position:Float, newNumerator:Float, newDenominator:Float):Void
	{
		if (newNumerator <= 0 || newDenominator <= 0)
			return;
		bpmChanges.addTimeSig(position, newNumerator, newDenominator);
		updateCurrentValues(time + offset);
		recomputeTrackers();
	}

	/** Recomputes the trackers and snaps the current step/beat/measure to them. **/
	function recomputeTrackers():Void
	{
		computeTrackers();
		curStep = _stepTracker;
		curBeat = _beatTracker;
		curBeatUnoffsetted = _beatTrackerUnoffsetted;
		curMeasure = _measureTracker;
	}

	inline function stepAt(songTime:Float):Float
	{
		return bpmChanges.stepAt(songTime + offset);
	}

	inline function beatAt(songTime:Float):Float
	{
		return bpmChanges.beatAt(songTime + offset);
	}

	inline function measureAt(songTime:Float):Float
	{
		return bpmChanges.measureAt(songTime + offset);
	}

	inline function stepTime(step:Float):Float
	{
		return bpmChanges.stepTime(step) - offset;
	}

	inline function beatTime(beat:Float):Float
	{
		return bpmChanges.beatTime(beat) - offset;
	}

	inline function measureTime(measure:Float):Float
	{
		return bpmChanges.measureTime(measure) - offset;
	}

	inline function reset():Void
	{
		time = 0;
		bpmChanges.setBase(bpm, 4, 4);
		updateCurrentValues(offset);
		recomputeTrackers();
	}

	inline function new(initialBpm:Float = 100, initialNumerator:Float = 4, initialDenominator:Float = 4):Void
	{
		bpmChanges = new BPMChangeArray(initialBpm, initialNumerator, initialDenominator);
		updateCurrentValues(offset);
		recomputeTrackers();
		active = true;
	}
}
