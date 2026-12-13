package sprites;

/**
 * This is another copy of UISprite, but with a different name and different properties, SPECIFICALLY for the health bar group.
 * @since Development
**/
@:publicFields
class HealthBarSprite implements Element {
	private static inline var HEALTH_BAR_SPRITE_GRADIENT_SHADER = '
		vec4 gradientOf6(int textureID, float gradientMode, vec4 c, vec4 c1, vec4 c2, vec4 c3, vec4 c4, vec4 c5, vec4 c6) {
			float y = clamp(vTexCoord.y, 0.0, 1.0);

			// Scale to [0..5]
			float fy = y * 5.0;
			int segment = int(floor(fy));       // 0..4
			float t = fract(fy);                // fractional part

			vec4 colors[6];
			colors[0] = c1;
			colors[1] = c2;
			colors[2] = c3;
			colors[3] = c4;
			colors[4] = c5;
			colors[5] = c6;

			// Lerp between current and next color
			return mix(getTextureColor(textureID, vTexCoord), mix(colors[segment], colors[segment + 1], t), gradientMode);
		}
	';

	// position in pixel (relative to upper left corner of Display)
	@posX @formula("uDisplayRotateX(vec2(mixHelperF(aPos.x, aPos.x - w, _flip), aPos.y))") var x:Float = 0.0;
	@posY @formula("uDisplayRotateY(vec2(mixHelperF(aPos.x, aPos.x - w, _flip), aPos.y))") var y:Float = 0.0;

	// size in pixel
	@sizeX @formula("mixHelperF(w, -w, _flip)") var w:Float = 0.0;
	@sizeY var h:Float = 0.0;

	// extra tex attributes for clipping
	@texX var clipX:Int = 0;
	@texY var clipY:Int = 0;
	@texW var clipWidth:Int = 200;
	@texH var clipHeight:Int = 200;

	// extra tex attributes to adjust texture within the clip
	@texPosX var clipPosX:Int = 0;
	@texPosY var clipPosY:Int = 0;
	@texSizeX var clipSizeX:Int = 200;
	@texSizeY var clipSizeY:Int = 200;

	@rotation @formula("uDisplayRotation(r)") var r:Float;

	@color var c:Color = 0xFFFFFFFF;
	@color var c1:Color = 0xFFFFFFFF;
	@color var c2:Color = 0xFFFFFFFF;
	@color var c3:Color = 0xFFFFFFFF;
	@color var c4:Color = 0xFFFFFFFF;
	@color var c5:Color = 0xFFFFFFFF;
	@color var c6:Color = 0xFFFFFFFF;

	@color private var alphaColor:Color = 0xFFFFFFFF;

	var alpha(get, set):Float;

	inline function get_alpha() {
		return alphaColor.aF;
	}

	inline function set_alpha(value:Float) {
		value = Math.max(value, 0);
		alphaColor.luminanceF = value;
		return alphaColor.aF = value;
	}

	// Palette guard: the health bar re-applies its actor palette every
	// frame, and each @color write stages six GPU attributes. The palette
	// arrays are stable (a fixed literal or the parsed charData colors),
	// so an identity check is enough to skip the re-upload.
	var appliedColors:Array<Color> = null;

	function setAllColors(colors:Array<Color>) {
		if (colors == appliedColors)
			return;
		appliedColors = colors;
		c1 = colors[0];
		c2 = colors[1];
		c3 = colors[2];
		c4 = colors[3];
		c5 = colors[4];
		c6 = colors[5];
	}

	static var healthBarProperties:Array<Float> = [];

	@varying @custom private var _flip:Float = 0.0;
	@varying @custom var gradientMode:Float = 0.0;

	var flip(get, set):Bool;

	inline function get_flip() {
		return _flip != 0.0;
	}

	inline function set_flip(value:Bool) {
		_flip = value ? 1.0 : 0.0;
		return value;
	}

	var type:HealthBarSpriteType = NONE;

	var isNone(get, never):Bool;

	inline function get_isNone() {
		return type == NONE;
	}

	var isHealthBar(get, never):Bool;

	inline function get_isHealthBar() {
		return type == HEALTH_BAR;
	}

	var isHealthIcon(get, never):Bool;

	inline function get_isHealthIcon() {
		return type == HEALTH_ICON;
	}

	var curID(default, null):Int;

	var OPTIONS = {texRepeatX: false, texRepeatY: false, blend: true};

	@varying @custom var texW:Float = 0.0;
	@varying @custom var texH:Float = 0.0;

	static function init(program:CustomProgram, name:String, texture:Texture) {
		program.setTexture(texture, name, true);
		if (Main.current.upscale) {
			program.injectIntoFragmentShader('$HEALTH_BAR_SPRITE_GRADIENT_SHADER\n\n${Shaders.UPSCALE_FRAGMENT_SHADER}');
			program.setColorFormula('
				(gradientMode > 0.0
					? gradientOf6(${name}_ID, gradientMode, c, c1, c2, c3, c4, c5, c6) * (c * alphaColor)
					: iconPixel(${name}_ID, vTexCoord, vec2(texW, 0.0), vec2(texH, 0.0)) * (c * alphaColor))
			');
		} else {
			program.injectIntoFragmentShader(HEALTH_BAR_SPRITE_GRADIENT_SHADER);
			program.setColorFormula('
				gradientOf6(${name}_ID, gradientMode, c, c1, c2, c3, c4, c5, c6) * (c * alphaColor)
			');
		}
	}

	function new() {}

	inline function changeID(id:Int) {
		var wValue = 300;
		var hValue = 150;
		var xValue = 0;
		var yValue = 0;

		if (isHealthBar) {
			wValue = Math.floor(healthBarProperties[0]);
			hValue = Math.floor(healthBarProperties[1]);
			id = 0;
		}

		if (isHealthIcon) {
			wValue = hValue = 150;
			yValue = 150 + (hValue * (id >> 3));
			id &= 0x7;
		}

		xValue += id * wValue;

		if ((w != wValue && clipWidth != wValue && clipSizeX != wValue) && (h != hValue && clipHeight != hValue && clipHeight != hValue)) {
			w = clipWidth = clipSizeX = wValue;
			h = clipHeight = clipSizeY = hValue;
		}

		clipX = xValue;
		clipY = yValue;

		curID = id;
	}
}

private enum abstract HealthBarSpriteType(Int) {
	var NONE;
	var HEALTH_BAR;
	var HEALTH_ICON;
}
