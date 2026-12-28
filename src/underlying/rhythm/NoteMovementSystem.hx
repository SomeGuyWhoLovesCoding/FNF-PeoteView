package underlying.rhythm;

import underlying.rhythm.NoteVB.VirtualNote;
import underlying.rhythm.NoteVB.VirtualSustain;

@:publicFields
class NoteMovementSystem {
	var interp:NoteMovementInterp = null;

	var hasInterp:Bool = false;

	function new(parent:NoteSystem) {}

	function setFormula(parent:NoteSystem, codeStr:String) {
		if (codeStr == null || StringTools.trim(codeStr) == "") {
			clearFormula(parent);
			return;
		}
		try {
			interp = new NoteMovementInterp(codeStr);
			hasInterp = true;
		} catch (e:Dynamic) {
			trace("NoteMovementInterp compilation failed: " + e);
			return;
		}
		parent.rebuildMovementLUTs();
	}

	function clearFormula(parent:NoteSystem) {
		interp = null;
		hasInterp = false;
		parent.rebuildMovementLUTs();
	}

	function run(parent:NoteSystem, noteSpr:VirtualNote, sustainSpr:VirtualSustain, receptor:Receptor, index:Int, type:Float, isHit:Bool) {

		var lane = Std.int(type) % parent.strumlines.length;
		var lutArr = parent.movementLUTs[lane];
		if (lutArr != null && index < lutArr.length) {
			var lut = lutArr[index];
			if (lut != null && lut.valid && lut.hasExtendedLUT) {
				var d = noteSpr.diff;

				noteSpr.scale = lut.lookupScale(d, receptor.note.scale) * receptor.note.scale;

				if (sustainSpr != null) {
					sustainSpr.r = lut.lookupSustainRot(d);
					var scrollMul = lut.lookupScrollMul(d);
					if (scrollMul != 1.0)
						sustainSpr.w = Math.round(sustainSpr.w * scrollMul);
					sustainSpr.followNote((isHit ? receptor.note.x : noteSpr.Sx) + receptor.sustainPivotX,
						(isHit ? receptor.note.y : noteSpr.Sy) + receptor.sustainPivotY, index);
				}

				return;
			}
		}

		#if linc_luajit_funkinview
		var playField = parent.parent;
		if (playField != null && playField.funkinviewlua != null) {
			var lua = playField.funkinviewlua;
			var returnValue = lua.callNoteFormula(noteSpr.diff, parent.parent.scrollSpeed, receptor.note.x, receptor.note.y, index, type);
			if (returnValue != null) {
				if (noteSpr != null) {
					noteSpr.Sx = Math.round(returnValue.x);
					noteSpr.Sy = Math.round(returnValue.y);
					noteSpr.scale = returnValue.scale * receptor.note.scale;
					if (returnValue.scrollMultiplier != 1)
						noteSpr.diff = Math.round(noteSpr.diff * returnValue.scrollMultiplier);
				}
				if (sustainSpr != null) {
					sustainSpr.r = returnValue.sustainRot;
					if (returnValue.scrollMultiplier != 1)
						sustainSpr.w = Math.round(sustainSpr.w * returnValue.scrollMultiplier);
					sustainSpr.followNote((isHit ? receptor.note.x : noteSpr.Sx) + receptor.sustainPivotX,
						(isHit ? receptor.note.y : noteSpr.Sy) + receptor.sustainPivotY, index);
				}
			}
		}
		#end
	}

	function dispose() {
		interp = null;
		hasInterp = false;
	}
}
