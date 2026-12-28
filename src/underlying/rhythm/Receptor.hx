package underlying.rhythm;

@:publicFields
class Receptor {
	var note:Note;

	var noteToHit:MetaNote;
	var noteToHit_sprite:Note;
	var noteToHit_spriteGen:Int = -1;
	var noteToHit_index:Int64;

	var sustainToHold:MetaNote;
	var sustainToHold_index:Int64;
	var sustainToHold_duration:Int;

	var botHitToCheck:Bool;
	var playerHitToCheck:Bool;

	var confirmTimer:ReceptorTimer;
	var sustainActive:Bool;
	var sustainResolved:Bool;

	var sustainPivotX:Int = 0;
	var sustainPivotY:Int = 0;

	function new(note:Note) {
		this.note = note;
		resetState();
	}

	function resetState() {
		noteToHit = null;
		noteToHit_sprite = null;
		noteToHit_spriteGen = -1;
		noteToHit_index = 0;

		sustainToHold = null;
		sustainToHold_index = 0;
		sustainToHold_duration = 0;

		botHitToCheck = false;
		playerHitToCheck = false;

		confirmTimer = new ReceptorTimer(Math.POSITIVE_INFINITY, Math.POSITIVE_INFINITY, Math.POSITIVE_INFINITY);
		sustainActive = false;
		sustainResolved = false;
	}

	inline function updateAnimation(songPosition:Float) {
		if (songPosition > confirmTimer.tailTime) {
			note.press();
			confirmTimer.tailTime = Math.POSITIVE_INFINITY;
		}

		if (songPosition > confirmTimer.endTime) {
			note.reset();
			confirmTimer.startTime = Math.POSITIVE_INFINITY;
			confirmTimer.endTime = Math.POSITIVE_INFINITY;
		}
	}
}
