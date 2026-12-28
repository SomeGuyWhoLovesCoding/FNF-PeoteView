package underlying.rhythm;

import underlying.rhythm.NoteskinRuntimeHelper;
import underlying.rhythm.NoteskinHandle.BasicNoteskinClip;


@:publicFields
class Note implements Element {
	static public var defaultAlpha:Float = 1;
	static public var defaultMissAlpha:Float = 0.5;

	@varying @custom @formula("ox * scale") public var ox:Int;
	@varying @custom @formula("oy * scale") public var oy:Int;
	@posX @formula("uDisplayRotateX(aPos + vec2(px, py) + vec2(ox, oy))") @set("properties") public var x:Int;
	@posY @formula("uDisplayRotateY(aPos + vec2(px, py) + vec2(ox, oy))") @set("properties") public var y:Int;

	@varying @sizeX @const @formula("clipWidth * scale") public var w:Int;
	@varying @sizeY @const @formula("clipHeight * scale") public var h:Int;
	@varying @custom @set("properties") public var scale:Float = 1.0;

	@rotation @formula("uDisplayRotation(r)") public var r:Float;

	@pivotX @const @formula("clipWidth * 0.5") public var px:Int;
	@pivotY @const @formula("clipHeight * 0.5") public var py:Int;

	@color public var c:Color = 0xFFFFFFFF;

	public var initialAlpha(default, set):Float = 1.0;

	inline public function set_initialAlpha(value:Float) {
		var a = value;
		if (a < 0) a = 0;
		if (a > 1) a = 1;
		initialAlpha = a;
		c.aF = a;
		c.luminanceF = a;
		c.alpha = Std.int(a * 255);
		return a;
	}

	@varying @custom @set("properties") public var addedAlpha:Float = 0.0;

	@texUnit public var texUnit:Int = 0;

	public var diff:Int = 0;
	public var scrollDirection:Int = 90;

	@texX var clipX:Int = 0;
	@texY var clipY:Int = 0;
	@texW var clipWidth:Int = 100;
	@texH var clipHeight:Int = 100;

	public var id:Int = 0;
	public var mania_for_clipruntimehelper:Int = 4;

	private var state:NoteState = IDLE;

	var handle:NoteskinHandle;

	var cachedClipHandle:NoteskinHandle;
	var cachedClipId:Int = -1;
	var cachedClipMania:Int = -1;
	var cachedClipState:NoteState = -1;

	public function new(x:Int, y:Int, w:Int, h:Int, handle:NoteskinHandle, scale:Float = 1.0, initialAlpha:Float = 1.0) {
		setProperties(x, y, scale, 0.0);
		clipWidth = w;
		clipHeight = h;
		setHandle(handle);
		reset();
		this.initialAlpha = initialAlpha;
	}

	static public function init(program:CustomProgram) {}

	inline public function changeID(id:Int) {
		this.id = id;
	}

	inline public function setHandle(handle:NoteskinHandle) {
		if (handle == null)
			return;
		this.handle = handle;
		texUnit = handle.texUnit;
		cachedClipHandle = null;
	}


	inline public function reset() {
		state = IDLE;
		if (handle == null)
			return;
		if (cachedClipHandle == handle
			&& cachedClipId == id
			&& cachedClipMania == mania_for_clipruntimehelper
			&& cachedClipState == IDLE)
			return;
		var clip = NoteskinRuntimeHelper.getIdleClip(handle, id, mania_for_clipruntimehelper);
		applyClipIfChanged(clip);
		cachedClipHandle = handle;
		cachedClipId = id;
		cachedClipMania = mania_for_clipruntimehelper;
		cachedClipState = IDLE;
	}

	public function toNote() {
		state = COLOR;
		if (handle == null)
			return;
		if (cachedClipHandle == handle
			&& cachedClipId == id
			&& cachedClipMania == mania_for_clipruntimehelper
			&& cachedClipState == COLOR)
			return;
		var clip = NoteskinRuntimeHelper.getColorClip(handle, id, mania_for_clipruntimehelper);
		applyClipIfChanged(clip);
		cachedClipHandle = handle;
		cachedClipId = id;
		cachedClipMania = mania_for_clipruntimehelper;
		cachedClipState = COLOR;
	}

	public function press() {
		state = PRESS;
		if (handle == null)
			return;
		if (cachedClipHandle == handle
			&& cachedClipId == id
			&& cachedClipMania == mania_for_clipruntimehelper
			&& cachedClipState == PRESS)
			return;
		var clip = NoteskinRuntimeHelper.getPressClip(handle, id, mania_for_clipruntimehelper);
		applyClipIfChanged(clip);
		cachedClipHandle = handle;
		cachedClipId = id;
		cachedClipMania = mania_for_clipruntimehelper;
		cachedClipState = PRESS;
	}

	public function confirm() {
		state = CONFIRM;
		if (handle == null)
			return;
		if (cachedClipHandle == handle
			&& cachedClipId == id
			&& cachedClipMania == mania_for_clipruntimehelper
			&& cachedClipState == CONFIRM)
			return;
		var clip = NoteskinRuntimeHelper.getConfirmClip(handle, id, mania_for_clipruntimehelper);
		applyClipIfChanged(clip);
		cachedClipHandle = handle;
		cachedClipId = id;
		cachedClipMania = mania_for_clipruntimehelper;
		cachedClipState = CONFIRM;
	}


	inline public function idle() {
		return state == IDLE;
	}

	inline public function isNote() {
		return state == COLOR;
	}

	inline public function pressed() {
		return state == PRESS;
	}

	inline public function confirmed() {
		return state == CONFIRM;
	}


	private inline function applyClip(clip:BasicNoteskinClip) {
		clipX = clip.clipX;
		clipY = clip.clipY;
		clipWidth = clip.clipW;
		clipHeight = clip.clipH;
		ox = clip.offsX;
		oy = clip.offsY;
	}

	private inline function applyClipIfChanged(clip:BasicNoteskinClip) {
		if (clipX == clip.clipX && clipY == clip.clipY && clipWidth == clip.clipW && clipHeight == clip.clipH && ox == clip.offsX && oy == clip.offsY)
			return;
		applyClip(clip);
	}
}
