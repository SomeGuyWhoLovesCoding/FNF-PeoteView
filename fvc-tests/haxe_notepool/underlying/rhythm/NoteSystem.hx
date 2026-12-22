package underlying.rhythm;

import peote.view.Buffer;

class NoteSystem {
	public static var notesBuf:Buffer<Note>;
	public static var sustainsBuf:Buffer<Sustain>;
	public static var typeToHandle:Array<Int> = [0];
	public var parent:Dynamic;
	public var noteSpawner:Dynamic;

	public function new() {}

	public static function clampLane(lane:Int, strumlineCount:Int):Int {
		if (lane < 0) return 0;
		if (strumlineCount <= 1) return 0;
		if (lane >= strumlineCount) return strumlineCount - 1;
		return lane;
	}
}
