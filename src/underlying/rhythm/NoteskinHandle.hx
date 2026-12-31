package underlying.rhythm;

import haxe.Json;
import sys.io.File;
import sys.FileSystem;
import tooling.fun.TextureSystem;









@:publicFields
class NoteskinHandle {

	var skinName:String = "";

	var textureKey:String = "";

	var texture:Texture = null;

	var texUnit:Int = 0;

	var texSlot:Int = 0;

	var loaded:Bool = false;

	var mania:Int = 1;

	var data:NoteskinData;
	var folder:String = "";


	static var DEFAULT_DATA:NoteskinData = {
		name: "default",
		sparrowImg: "sheet.png",
		configMania: [
			{
				offsetX: 0,
				offsetY: 0,
				gap: 112,
				scale: 1.0,
				idleIndexes: [0, 1, 2, 3],
				pressIndexes: [0, 1, 2, 3],
				colorIndexes: [0, 1, 2, 3],
				confirmIndexes: [0, 1, 2, 3],
				holdBodyIndexes: [0, 1, 2, 3],
				holdTailIndexes: [0, 1, 2, 3]
			}
		],
		clip: [
			{
				idle: {
					clipX: 436,
					clipY: 301,
					clipW: 109,
					clipH: 111,
					offsX: 0,
					offsY: 0
				},
				press: {
					clipX: 546,
					clipY: 301,
					clipW: 99,
					clipH: 100,
					offsX: 0,
					offsY: 0
				},
				color: {
					clipX: 226,
					clipY: 384,
					clipW: 108,
					clipH: 110,
					offsX: 0,
					offsY: 0
				},
				confirm: {
					clipX: 1,
					clipY: 1,
					clipW: 240,
					clipH: 243,
					offsX: 0,
					offsY: 0
				},
				holdBody: {
					clipX: 145,
					clipY: 467,
					clipW: 35,
					clipH: 31,
					offsX: 0,
					offsY: 0
				},
				holdTail: {
					clipX: 73,
					clipY: 467,
					clipW: 35,
					clipH: 45,
					offsX: 0,
					offsY: 0
				}
			},
			{
				idle: {
					clipX: 114,
					clipY: 357,
					clipW: 111,
					clipH: 109,
					offsX: 0,
					offsY: 0
				},
				press: {
					clipX: 548,
					clipY: 191,
					clipW: 99,
					clipH: 98,
					offsX: 0,
					offsY: 0
				},
				color: {
					clipX: 1,
					clipY: 245,
					clipW: 112,
					clipH: 110,
					offsX: 0,
					offsY: 0
				},
				confirm: {
					clipX: 242,
					clipY: 1,
					clipW: 191,
					clipH: 192,
					offsX: 0,
					offsY: 0
				},
				holdBody: {
					clipX: 181,
					clipY: 467,
					clipW: 35,
					clipH: 30,
					offsX: 0,
					offsY: 0
				},
				holdTail: {
					clipX: 1,
					clipY: 467,
					clipW: 35,
					clipH: 45,
					offsX: 0,
					offsY: 0
				}
			},
			{
				idle: {
					clipX: 436,
					clipY: 191,
					clipW: 111,
					clipH: 109,
					offsX: 0,
					offsY: 0
				},
				press: {
					clipX: 444,
					clipY: 413,
					clipW: 101,
					clipH: 99,
					offsX: 0,
					offsY: 0
				},
				color: {
					clipX: 1,
					clipY: 356,
					clipW: 112,
					clipH: 110,
					offsX: 0,
					offsY: 0
				},
				confirm: {
					clipX: 242,
					clipY: 194,
					clipW: 193,
					clipH: 189,
					offsX: 0,
					offsY: 0
				},
				holdBody: {
					clipX: 217,
					clipY: 495,
					clipW: 35,
					clipH: 30,
					offsX: 0,
					offsY: 0
				},
				holdTail: {
					clipX: 37,
					clipY: 467,
					clipW: 35,
					clipH: 45,
					offsX: 0,
					offsY: 0
				}
			},
			{
				idle: {
					clipX: 114,
					clipY: 245,
					clipW: 110,
					clipH: 111,
					offsX: 0,
					offsY: 0
				},
				press: {
					clipX: 546,
					clipY: 402,
					clipW: 97,
					clipH: 99,
					offsX: 0,
					offsY: 0
				},
				color: {
					clipX: 335,
					clipY: 413,
					clipW: 108,
					clipH: 110,
					offsX: 0,
					offsY: 0
				},
				confirm: {
					clipX: 434,
					clipY: 1,
					clipW: 189,
					clipH: 189,
					offsX: 0,
					offsY: 0
				},
				holdBody: {
					clipX: 181,
					clipY: 498,
					clipW: 35,
					clipH: 30,
					offsX: 0,
					offsY: 0
				},
				holdTail: {
					clipX: 109,
					clipY: 467,
					clipW: 35,
					clipH: 45,
					offsX: 0,
					offsY: 0
				}
			}
		]
	};

	static function defaultData():NoteskinData {
		var src = DEFAULT_DATA;
		return {
			name: src.name,
			sparrowImg: src.sparrowImg,
			configMania: [
				for (cfg in src.configMania)
					{
						offsetX: cfg.offsetX,
						offsetY: cfg.offsetY,
						gap: cfg.gap,
						scale: cfg.scale,
						idleIndexes: cfg.idleIndexes.copy(),
						pressIndexes: cfg.pressIndexes.copy(),
						colorIndexes: cfg.colorIndexes.copy(),
						confirmIndexes: cfg.confirmIndexes.copy(),
						holdBodyIndexes: cfg.holdBodyIndexes.copy(),
						holdTailIndexes: cfg.holdTailIndexes.copy()
					}
			],
			clip: [
				for (c in src.clip)
					{
						idle: cloneClip(c.idle),
						press: cloneClip(c.press),
						color: cloneClip(c.color),
						confirm: cloneClip(c.confirm),
						holdBody: cloneClip(c.holdBody),
						holdTail: cloneClip(c.holdTail)
					}
			]
		};
	}

	static inline function cloneClip(c:BasicNoteskinClip):BasicNoteskinClip {
		return {
			clipX: c.clipX,
			clipY: c.clipY,
			clipW: c.clipW,
			clipH: c.clipH,
			offsX: c.offsX,
			offsY: c.offsY,
			rotation: c.rotation
		};
	}

	function new(skin:String) {
		skinName = skin;
		folder = 'assets/images/noteskins/$skin';
		var path = Paths.asset('$folder/data.json');

		var rawData:Dynamic = null;
		try {
			var content = File.getContent(path);
			rawData = Json.parse(content);
		} catch (e) {
			trace('NoteskinHandle: failed to load data.json at "$path" ($e); falling back to DEFAULT_DATA');
			data = defaultData();
			return;
		}

		var rawClips:Array<Dynamic> = rawData.clip;
		var clips:Array<NoteskinReceptorProperties> = [];

		if (rawClips != null) {
			for (rawClip in rawClips) {
				clips.push({
					idle: parseClip(rawClip.idle),
					press: parseClip(rawClip.press),
					color: parseClip(rawClip.color),
					confirm: parseClip(rawClip.confirm),
					holdBody: parseClip(rawClip.holdBody),
					holdTail: parseClip(rawClip.holdTail)
				});
			}
		}

		var rawConfigMania:Array<Dynamic> = rawData.configMania;
		var configs:Array<NoteskinConfig> = [];

		if (rawConfigMania != null) {
			for (rawConfig in rawConfigMania) {
				configs.push(parseConfig(rawConfig));
			}
		}

		data = {
			name: rawData.name != null ? rawData.name : "default",
			sparrowImg: rawData.sparrowImg != null ? rawData.sparrowImg : "notes.png",
			configMania: configs,
			clip: clips
		};
	}





	function loadTexture():Void {
		if (loaded)
			return;

		var sheetPath = Paths.asset('$folder/${data.sparrowImg}');
		if (!FileSystem.exists(sheetPath)) {
			trace('NoteskinHandle: sheet texture not found at "$sheetPath" for skin "$skinName" (data.name="${data.name}")');
			return;
		}

		textureKey = 'noteskin_${skinName}';

		TextureSystem.createTexture(textureKey, sheetPath, false, true);

		texture = TextureSystem.getTexture(textureKey);
		if (texture == null) {
			trace('NoteskinHandle: TextureSystem.createTexture failed for skin "$skinName" (key=$textureKey)');
			return;
		}

		texUnit = NoteskinManager.registerTexture(texture);
		texSlot = 0;

		loaded = true;
		trace('NoteskinHandle: loaded skin "$skinName" (data.name="${data.name}") sheet (${texture.width}x${texture.height}) '
			+ 'into TextureSystem.pool["$textureKey"] and NoteskinManager.textureCache[$texUnit]');
	}




	function setProgramsTexture(program:CustomProgram, identifier:String = "noteTexV2") {
		if (NoteskinManager.textureCache == null || NoteskinManager.textureCache.length == 0) {
			trace('NoteskinHandle.setProgramsTexture: NoteskinManager.textureCache is empty — skipping');
			return;
		}
		program.setMultiTexture(NoteskinManager.textureCache, identifier);
	}

	function setProgramsNoteShader(program:CustomProgram) {
		program.injectIntoFragmentShader('
			vec4 why(int textureID, float addedAlpha, float colorAlpha)
			{
				vec4 tex = getTextureColor(textureID, vTexCoord);
				if (tex.a == 0.0) return tex;
				// The overlap illusion: color.alpha is the base and each
				// extra folded note adds one more base layer.
				float newA = clamp(tex.a * colorAlpha * (1.0 + min(addedAlpha, 255.0)), 0.0, 1.0);
				return vec4(tex.rgb * (newA / tex.a), newA);
			}
		');
		program.setColorFormula('vec4(c.rgb, 1.0) * why(noteTexV2_ID, addedAlpha, c.a)');
	}







	function setProgramsSustainShader(program:CustomProgram) {
		if (texture == null) {
			trace('NoteskinHandle.setProgramsSustainShader: texture is null for "${data.name}" — skipping');
			return;
		}

		var invTileW = Util.toFloatString(1.0 / texture.width);
		var invTileH = Util.toFloatString(1.0 / texture.height);

		program.injectIntoFragmentShader('
			// --- Rotation helper ---
			// Rotates a [0,1] UV by 0 / 90 / 180 / 270 degrees.
			// Uses range checks instead of == because texRotation is a
			// @varying float | interpolation between vertices can introduce
			// tiny precision drift (e.g. 89.9998) that breaks exact compares.
			vec2 sustainRotateUV(vec2 uv, float rot) {
				rot = mod(rot + 360.0, 360.0);
				if (rot > 45.0 && rot < 135.0)       return vec2(uv.y, 1.0 - uv.x);
				if (rot >= 135.0 && rot < 225.0)     return vec2(1.0 - uv.x, 1.0 - uv.y);
				if (rot >= 225.0 && rot < 315.0)     return vec2(1.0 - uv.y, uv.x);
				return uv;
			}

			bool sustainIsSwapped(float rot) {
				rot = mod(rot + 360.0, 360.0);
				return (rot > 45.0 && rot < 135.0) || (rot >= 225.0 && rot < 315.0);
			}

			vec4 slice(int textureID, vec4 bodyCoord, vec4 tailCoord, float texRotation, float invTileW, float invTileH) {
				vec2 coord = vTexCoord;

				// After rotation, the length-axis and thickness-axis may swap.
				// For 0 / 180 the rect\'s width (z) is along the sustain length
				// and height (w) is across the thickness. For 90 / 270 they swap.
				bool swapped = sustainIsSwapped(texRotation);

				float bodyLen   = swapped ? bodyCoord.w : bodyCoord.z;
				float bodyThick = swapped ? bodyCoord.z : bodyCoord.w;
				float tailLen   = swapped ? tailCoord.w : tailCoord.z;
				float tailThick = swapped ? tailCoord.z : tailCoord.w;

				float drawLen   = vSize.x;  // sustain length (drawn)
				float drawThick = vSize.y;  // sustain thickness (drawn)

				// Body scale | used ONLY for body tiling.
				float bodyPxScale = drawThick / max(bodyThick, 0.001);
				float bodyDrawLen = bodyLen * bodyPxScale;

				// Tail scale | uses the TAIL\'s own thickness, NOT the body\'s.
				// This preserves the tail\'s native aspect ratio regardless of
				// how the body\'s thickness compares. Without this, when the
				// sustain\'s thickness drops below the tail\'s native thickness,
				// the tail\'s length and thickness scales diverge and the tail
				// appears stretched along its length.
				float tailPxScale = drawThick / max(tailThick, 0.001);
				float tailDrawLen = tailLen * tailPxScale;

				vec2 localCoord;
				vec4 rect;

				if (tailDrawLen >= drawLen) {
					// --- Tail doesn\'t fit (or exactly fits) ---
					// Render ONLY the tail, CROPPED to the sustain length.
					// The tail texture is sampled at its NATIVE scale | we
					// show only the fraction that fits, not stretched.
					// This prevents the tail from disappearing when the
					// sustain is too short (which happened because UVs were
					// being compressed beyond the texture bounds).
					float visibleFrac = drawLen / max(tailDrawLen, 0.001);
					visibleFrac = min(visibleFrac, 1.0);
					// Show the TIP of the tail (the end cap), which is the
					// visible portion at the sustain\'s end.
					localCoord = vec2(1.0 - visibleFrac + coord.x * visibleFrac, coord.y);
					rect = tailCoord;
				} else {
					// --- Normal: body fills [0, tailStart], tail fills [tailStart, 1] ---
					float tailStart = 1.0 - (tailDrawLen / max(drawLen, 0.001));

					if (coord.x > tailStart) {
						// Tail region | remap coord.x from [tailStart, 1] to [0, 1]
						// so the tail texture spans its full length within this region.
						localCoord = vec2(
							(coord.x - tailStart) / max(1.0 - tailStart, 0.001),
							coord.y
						);
						rect = tailCoord;
					} else {
						// Body region - tile along the length using fract().
						// Map [0, tailStart] -> [N, 0] so tailStart always
						// lands on a tile boundary (fract = 0), matching the
						// old shader\'s (1.0 - coord.x / tail.x) approach.
						float numTiles = tailStart * drawLen / max(bodyDrawLen, 0.001);
						float tiledX = fract((1.0 - coord.x / max(tailStart, 0.001)) * numTiles);
						localCoord = vec2(tiledX, coord.y);
						rect = bodyCoord;
					}
				}

				// Rotate the local coord within [0,1], then map to
				// full-texture UV space using the rect\'s pixel position+size.
				// invTileW / invTileH are baked as float literals at shader
				// injection time (1.0/texture.width, 1.0/texture.height).
				vec2 rotated = sustainRotateUV(localCoord, texRotation);
				vec2 uv = (rect.xy + rotated * rect.zw) * vec2(invTileW, invTileH);

				// Clamp to [0,1] to prevent out-of-bounds sampling when
				// coords are near texture edges (which made the tail disappear).
				uv = clamp(uv, vec2(0.0), vec2(1.0));

				return getTextureColor(textureID, uv);
			}
		');

		program.setColorFormula('c * slice(noteTexV2_ID, vec4(bodyX, bodyY, bodyW, bodyH), vec4(tailX, tailY, tailW, tailH), texRotation, $invTileW, $invTileH)');
	}



	function dispose() {
		loaded = false;
		texture = null;
		textureKey = "";
		texUnit = 0;
		texSlot = 0;
	}


	inline function getClip(index:Int):NoteskinReceptorProperties {
		if (data.clip != null && index >= 0 && index < data.clip.length) {
			return data.clip[index];
		}
		return defaultClip();
	}

	inline function getClipState(index:Int, state:Int):BasicNoteskinClip {
		var clip = getClip(index);
		return switch (state) {
			case 0: clip.idle;
			case 1: clip.color;
			case 2: clip.press;
			case 3: clip.confirm;
			case 4: clip.holdBody;
			case 5: clip.holdTail;
			default: clip.idle;
		};
	}

	static inline function getIndexesForState(config:NoteskinConfig, state:Int):Array<Int> {
		return switch (state) {
			case 0: config.idleIndexes;
			case 1: config.colorIndexes;
			case 2: config.pressIndexes;
			case 3: config.confirmIndexes;
			case 4: config.holdBodyIndexes;
			case 5: config.holdTailIndexes;
			default: config.idleIndexes;
		};
	}

	static function parseClip(raw:Dynamic):BasicNoteskinClip {
		return {
			clipX: raw.clipX,
			clipY: raw.clipY,
			clipW: raw.clipW,
			clipH: raw.clipH,
			offsX: raw.offsX,
			offsY: raw.offsY,
			rotation: TextureRotation.parse(raw.rotation)
		};
	}

	static function parseConfig(raw:Dynamic):NoteskinConfig {
		var oldIndexes:Array<Int> = raw.indexes;
		var hasOld = oldIndexes != null && oldIndexes.length > 0;

		return {
			offsetX: raw.offsetX != null ? raw.offsetX : 0,
			offsetY: raw.offsetY != null ? raw.offsetY : 0,
			gap: raw.gap != null ? raw.gap : 112,
			scale: raw.scale != null ? raw.scale : 1.0,
			idleIndexes: raw.idleIndexes != null ? raw.idleIndexes : [],
			pressIndexes: raw.pressIndexes != null ? raw.pressIndexes : [],
			colorIndexes: raw.colorIndexes != null ? raw.colorIndexes : [],
			confirmIndexes: raw.confirmIndexes != null ? raw.confirmIndexes : [],
			holdBodyIndexes: raw.holdBodyIndexes != null ? raw.holdBodyIndexes : [],
			holdTailIndexes: raw.holdTailIndexes != null ? raw.holdTailIndexes : []
		};
	}

	static function defaultClip():NoteskinReceptorProperties {
		return {
			idle: {
				clipX: 0,
				clipY: 0,
				clipW: 100,
				clipH: 100,
				offsX: 0,
				offsY: 0
			},
			press: {
				clipX: 0,
				clipY: 0,
				clipW: 100,
				clipH: 100,
				offsX: 0,
				offsY: 0
			},
			color: {
				clipX: 0,
				clipY: 0,
				clipW: 100,
				clipH: 100,
				offsX: 0,
				offsY: 0
			},
			confirm: {
				clipX: 0,
				clipY: 0,
				clipW: 100,
				clipH: 100,
				offsX: 0,
				offsY: 0
			},
			holdBody: {
				clipX: 0,
				clipY: 0,
				clipW: 35,
				clipH: 31,
				offsX: 0,
				offsY: 0
			},
			holdTail: {
				clipX: 0,
				clipY: 0,
				clipW: 35,
				clipH: 45,
				offsX: 0,
				offsY: 0
			}
		};
	}
}


enum abstract TextureRotation(Float) from Float to Float {
	var POS0 = 0.0;
	var POS90 = 90.0;
	var POS180 = 180.0;
	var NEG90 = -90.0;

	public inline function next():TextureRotation {
		var v:Float = this;
		if (v == 0.0)
			return POS90;
		if (v == 90.0)
			return POS180;
		if (v == 180.0)
			return NEG90;
		return POS0;
	}

	public inline function prev():TextureRotation {
		var v:Float = this;
		if (v == 0.0)
			return NEG90;
		if (v == 90.0)
			return POS0;
		if (v == 180.0)
			return POS90;
		return POS180;
	}

	public inline function toDegrees():Int {
		return Std.int(this);
	}

	public static function parse(val:Dynamic):TextureRotation {
		if (val == null)
			return POS0;

		if (Std.isOfType(val, Float)) {
			var f:Float = val;
			if (f == 0.0)
				return POS0;
			if (f == 90.0)
				return POS90;
			if (f == 180.0)
				return POS180;
			if (f == -90.0)
				return NEG90;
			return POS0;
		}

		var s:String = Std.string(val);
		return switch (s.toLowerCase()) {
			case "pos0": POS0;
			case "pos90": POS90;
			case "pos180": POS180;
			case "neg90": NEG90;
			default: POS0;
		};
	}
}


@:publicFields
@:structInit
class NoteskinData {
	var name:String;
	var sparrowImg:String;
	var configMania:Array<NoteskinConfig>;
	var clip:Array<NoteskinReceptorProperties>;
}


@:publicFields
@:structInit
class NoteskinConfig {
	var offsetX:Int;
	var offsetY:Int;
	var gap:Int;
	var scale:Float;

	var idleIndexes:Array<Int>;
	var pressIndexes:Array<Int>;
	var colorIndexes:Array<Int>;
	var confirmIndexes:Array<Int>;
	var holdBodyIndexes:Array<Int>;
	var holdTailIndexes:Array<Int>;
}


@:publicFields
@:structInit
class NoteskinReceptorProperties {
	var idle:BasicNoteskinClip;
	var press:BasicNoteskinClip;
	var color:BasicNoteskinClip;
	var confirm:BasicNoteskinClip;
	var holdBody:BasicNoteskinClip;
	var holdTail:BasicNoteskinClip;
}


@:publicFields
@:structInit
class BasicNoteskinClip {
	var clipX:Int;
	var clipY:Int;
	var clipW:Int;
	var clipH:Int;
	var offsX:Int;
	var offsY:Int;
	var rotation:TextureRotation = POS0;
}
