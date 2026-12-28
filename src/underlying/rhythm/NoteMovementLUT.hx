package underlying.rhythm;

import haxe.ds.Vector;

@:publicFields
class NoteMovementLUT {
	static var DEFAULT_MIN_DIFF:Int = -2048;
	static var DEFAULT_MAX_DIFF:Int = 2048;

	var cosDir:Float = 1.0;
	var sinDir:Float = 0.0;

	var offsetX:Vector<Int>;
	var offsetY:Vector<Int>;

	var scaleLUT:Vector<Float>;
	var sustainRotLUT:Vector<Float>;
	var scrollMulLUT:Vector<Float>;

	var minDiff:Int = 0;
	var maxDiff:Int = 0;
	var entries:Int = 0;

	var valid:Bool = false;

	var hasExtendedLUT:Bool = false;

	function new() {}


	function build(scrollDirection:Float, ?minDiff:Int, ?maxDiff:Int) {
		this.minDiff = minDiff != null ? minDiff : DEFAULT_MIN_DIFF;
		this.maxDiff = maxDiff != null ? maxDiff : DEFAULT_MAX_DIFF;
		this.entries = this.maxDiff - this.minDiff + 1;

		this.cosDir = Math.cos(scrollDirection * 0.01745329);
		this.sinDir = Math.sin(scrollDirection * 0.01745329);

		ensureCapacity();

		var c = cosDir;
		var s = sinDir;
		var base = this.minDiff;

		for (i in 0...entries) {
			var d:Float = base + i;
			offsetX[i] = Math.round(d * c);
			offsetY[i] = Math.round(d * s);
		}

		hasExtendedLUT = false;
		scaleLUT = null;
		sustainRotLUT = null;
		scrollMulLUT = null;
		valid = true;
	}


	function buildWithInterp(interp:NoteMovementInterp,
			scrollDirection:Float,
			scrollSpeed:Float,
			receptorX:Float, receptorY:Float,
			receptorScale:Float,
			index:Float, type:Float,
			?minDiff:Int, ?maxDiff:Int) {
		this.minDiff = minDiff != null ? minDiff : DEFAULT_MIN_DIFF;
		this.maxDiff = maxDiff != null ? maxDiff : DEFAULT_MAX_DIFF;
		this.entries = this.maxDiff - this.minDiff + 1;

		this.cosDir = Math.cos(scrollDirection * 0.01745329);
		this.sinDir = Math.sin(scrollDirection * 0.01745329);

		ensureCapacity();

		if (scaleLUT == null || scaleLUT.length < entries)
			scaleLUT = new Vector<Float>(entries);
		if (sustainRotLUT == null || sustainRotLUT.length < entries)
			sustainRotLUT = new Vector<Float>(entries);
		if (scrollMulLUT == null || scrollMulLUT.length < entries)
			scrollMulLUT = new Vector<Float>(entries);

		var baseResult = new NoteFormulaResult();
		var c = cosDir;
		var s = sinDir;
		var base = this.minDiff;

		var sweep = new NoteFastSweep(interp, base);

		for (i in 0...entries) {
			var diff:Float = base + i;

			baseResult.x = receptorX;
			baseResult.y = receptorY;
			baseResult.scale = 1.0;
			baseResult.sustainRot = 0.0;
			baseResult.scrollMultiplier = 1.0;

			var result = sweep.run(i, diff, scrollSpeed, receptorX, receptorY, index, type, baseResult);
			if (result != null) {
				offsetX[i] = Math.round(result.x - receptorX);
				offsetY[i] = Math.round(result.y - receptorY);
				scaleLUT[i] = result.scale;
				sustainRotLUT[i] = result.sustainRot;
				scrollMulLUT[i] = result.scrollMultiplier;
			} else {
				offsetX[i] = Math.round(diff * c);
				offsetY[i] = Math.round(diff * s);
				scaleLUT[i] = 1.0;
				sustainRotLUT[i] = 0.0;
				scrollMulLUT[i] = 1.0;
			}
		}

		hasExtendedLUT = true;
		valid = true;
	}


	inline function lookupX(d:Int):Int {
		var idx = d - minDiff;
		if (idx >= 0 && idx < entries)
			return offsetX[idx];
		return Math.round(d * cosDir);
	}

	inline function lookupY(d:Int):Int {
		var idx = d - minDiff;
		if (idx >= 0 && idx < entries)
			return offsetY[idx];
		return Math.round(d * sinDir);
	}

	inline function lookupScale(d:Int, defaultScale:Float):Float {
		if (!hasExtendedLUT)
			return defaultScale;
		var idx = d - minDiff;
		if (idx >= 0 && idx < entries)
			return scaleLUT[idx];
		return 1.0;
	}

	inline function lookupSustainRot(d:Int):Float {
		if (!hasExtendedLUT)
			return 0.0;
		var idx = d - minDiff;
		if (idx >= 0 && idx < entries)
			return sustainRotLUT[idx];
		return 0.0;
	}

	inline function lookupScrollMul(d:Int):Float {
		if (!hasExtendedLUT)
			return 1.0;
		var idx = d - minDiff;
		if (idx >= 0 && idx < entries)
			return scrollMulLUT[idx];
		return 1.0;
	}


	inline function ensureCapacity() {
		if (offsetX == null || offsetX.length < entries) {
			offsetX = new Vector<Int>(entries);
			offsetY = new Vector<Int>(entries);
		}
	}

	function dispose() {
		offsetX = null;
		offsetY = null;
		scaleLUT = null;
		sustainRotLUT = null;
		scrollMulLUT = null;
		valid = false;
		hasExtendedLUT = false;
	}
}
