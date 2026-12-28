package underlying.rhythm;











class Sustain implements Element {
	@posX @formula("uDisplayRotateX(aPos)") @set("properties") public var x:Int;
	@posY @formula("uDisplayRotateY(aPos)") @set("properties") public var y:Int;

	@varying @sizeX @formula("w * speed") @set("properties") public var w:Int;
	@varying @sizeY @formula("h * scale") @set("properties") public var h:Int;

	@rotation @formula("uDisplayRotation(r)") @set("properties") public var r:Float;
	@pivotY @const @formula("h * 0.5") public var py:Int;

	@color public var c:Color = 0xFFFFFFFF;

	@varying @custom @set("properties") public var speed:Float = 1.0;
	@varying @custom @set("properties") public var scale:Float = 1.0;


	@texUnit public var texUnit:Int = 0;


	@varying @custom @set("properties") public var bodyX:Int = 0;
	@varying @custom @set("properties") public var bodyY:Int = 0;
	@varying @custom @set("properties") public var bodyW:Int = 0;
	@varying @custom @set("properties") public var bodyH:Int = 0;

	@varying @custom @set("properties") public var tailX:Int = 0;
	@varying @custom @set("properties") public var tailY:Int = 0;
	@varying @custom @set("properties") public var tailW:Int = 0;
	@varying @custom @set("properties") public var tailH:Int = 0;

	@varying @custom @set("properties") public var texRotation:Int = 0;


	static public var defaultAlpha:Float = 0.6;
	static public var defaultMissAlpha:Float = 0.3;

	public var length:Int;
	public var diff:Int = 0;
	public var scrollDirection:Int = 90;

	static public var holdCoords:Array<Array<Float>> = [];
	static public var rotations:Array<Int> = [];

	public var mania_for_clipruntimehelper:Int = 4;

	public var handle:NoteskinHandle;

	var cachedClipHandle:NoteskinHandle;
	var cachedClipId:Int = -1;
	var cachedClipMania:Int = -1;

	static public function init(program:CustomProgram) {}

	inline public function new(x:Int, y:Int, w:Int, h:Int, handle:NoteskinHandle, r:Float, s:Float, sc:Float, tile:Int) {
		this.handle = handle;
		setProperties(x, y, w, h, r, s, sc, 0, 36, 20, 36, 40, 36, 20, 36, 0);
		setHandle(handle);
	}



	inline public function setHandle(handle:NoteskinHandle) {
		if (handle == null)
			return;
		this.handle = handle;
		texUnit = handle.texUnit;
	}

	inline public function changeID(id:Int) {
		if (cachedClipHandle == handle && cachedClipId == id && cachedClipMania == mania_for_clipruntimehelper)
			return;
		var bodyClip = NoteskinRuntimeHelper.getHoldBodyClip(handle, id, mania_for_clipruntimehelper);
		var tailClip = NoteskinRuntimeHelper.getHoldTailClip(handle, id, mania_for_clipruntimehelper);

		bodyX = bodyClip.clipX;
		bodyY = bodyClip.clipY;
		bodyW = bodyClip.clipW;
		bodyH = bodyClip.clipH;

		tailX = tailClip.clipX;
		tailY = tailClip.clipY;
		tailW = tailClip.clipW;
		tailH = tailClip.clipH;

		h = bodyH;

		texRotation = bodyClip.rotation.toDegrees();

		cachedClipHandle = handle;
		cachedClipId = id;
		cachedClipMania = mania_for_clipruntimehelper;
	}
}
