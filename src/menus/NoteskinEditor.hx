package menus;

import haxe.Json;
import sys.io.File as Sys_Fili;
import sys.FileSystem;
import lime.app.Application;
import lime.math.Vector2;
import lime.ui.KeyCode;
import lime.ui.KeyModifier;
import lime.ui.MouseButton;
import lime.ui.MouseCursor;
import lime.ui.MouseWheelMode;
import underlying.rhythm.NoteskinHandle.BasicNoteskinClip;
import underlying.rhythm.NoteskinHandle.NoteskinConfig;
import underlying.rhythm.NoteskinHandle.NoteskinData;
import underlying.rhythm.NoteskinHandle.NoteskinReceptorProperties;
import underlying.rhythm.NoteskinHandle.TextureRotation;
import underlying.rhythm.NoteskinRuntimeHelper;

using StringTools;


private enum abstract EditState(Int) from Int to Int {
	var IDLE;
	var COLOR;
	var PRESS;
	var CONFIRM;
	var HOLD_BODY;
	var HOLD_TAIL;
}

private enum abstract EditMode(Int) from Int to Int {
	var CLIP_POS;
	var CLIP_SIZE;
	var OFFSET;
	var CLIP_ID;
	var GLOBAL_TRANSFORM;
}

private enum abstract ConfirmationPopupType(Int) from Int to Int {
	var NONE;
	var SAVE;
	var IMPORT_VANILLA;
	var IMPORT_LETTERED;
	var SWITCH_NOTESKIN;
	var EXIT;
}


typedef GuiAtlasFrame = {
	var name:String;
	var x:Int;
	var y:Int;
	var width:Int;
	var height:Int;
	var frameX:Int;
	var frameY:Int;
	var frameWidth:Int;
	var frameHeight:Int;
};


@:publicFields
class NoteskinGUISprite implements Element {
	@posX @formula("uDisplayRotateX(aPos)") var x:Float = 0.0;
	@posY @formula("uDisplayRotateY(aPos)") var y:Float = 0.0;

	@sizeX var w:Float = 0.0;
	@sizeY var h:Float = 0.0;

	@texX var clipX:Int = 0;
	@texY var clipY:Int = 0;
	@texW var clipWidth:Int = 191;
	@texH var clipHeight:Int = 97;

	@texPosX var clipPosX:Int = 0;
	@texPosY var clipPosY:Int = 0;
	@custom @varying @texSizeX var clipSizeX:Int = 191;
	@custom @varying @texSizeY var clipSizeY:Int = 97;

	@rotation @formula("uDisplayRotation(r)") var r:Float = 0.0;

	@color var c:Color = 0xFFFFFFFF;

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

	@varying @custom private var _flip:Float = 0.0;
	@varying @custom var plainColor:Float = 0.0;

	var flip(get, set):Bool;

	inline function get_flip() {
		return _flip != 0.0;
	}

	inline function set_flip(value:Bool) {
		_flip = value ? 1.0 : 0.0;
		return value;
	}

	var curID(default, null):Int = 0;

	var OPTIONS = {texRepeatX: false, texRepeatY: false, blend: true};

	static inline var ATLAS_W:Int = 1024;
	static inline var ATLAS_H:Int = 512;

	public static var ATLAS_FRAMES:Array<GuiAtlasFrame> = [
		{
			name: "instance 10000",
			x: 0,
			y: 0,
			width: 191,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10001",
			x: 0,
			y: 97,
			width: 191,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10002",
			x: 191,
			y: 0,
			width: 191,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10003",
			x: 0,
			y: 194,
			width: 191,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10004",
			x: 191,
			y: 97,
			width: 191,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10005",
			x: 382,
			y: 0,
			width: 191,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10006",
			x: 573,
			y: 0,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10007",
			x: 0,
			y: 388,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10008",
			x: 191,
			y: 291,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10009",
			x: 382,
			y: 194,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10010",
			x: 484,
			y: 97,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10011",
			x: 101,
			y: 388,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10012",
			x: 292,
			y: 291,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10013",
			x: 483,
			y: 194,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10014",
			x: 202,
			y: 388,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10015",
			x: 393,
			y: 291,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10016",
			x: 303,
			y: 388,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10017",
			x: 0,
			y: 291,
			width: 191,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10018",
			x: 191,
			y: 194,
			width: 191,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10019",
			x: 494,
			y: 291,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10020",
			x: 404,
			y: 388,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10021",
			x: 505,
			y: 388,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10022",
			x: 382,
			y: 97,
			width: 102,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10023",
			x: 585,
			y: 97,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
		{
			name: "instance 10024",
			x: 584,
			y: 194,
			width: 101,
			height: 97,
			frameX: 0,
			frameY: 0,
			frameWidth: 191,
			frameHeight: 97
		},
	];

	static function init(program:CustomProgram, name:String, texture:Texture) {
		program.setTexture(texture, name, true);

		if (Main.current.upscale) {
			program.injectIntoFragmentShader(Shaders.UPSCALE_FRAGMENT_SHADER);
			program.setColorFormula('
                mix(iconPixel(${name}_ID, vTexCoord, vec2(clipSizeX, 0.0), vec2(clipSizeY, 0.0)), c, plainColor) * alphaColor
            ');
		} else {
			program.injectIntoFragmentShader('
                vec4 getTexColor( int textureID, vec4 c, float plainColor )
                {
                    return mix(getTextureColor(textureID, vTexCoord), c, plainColor);
                }
            ');
			program.setColorFormula('getTexColor(${name}_ID, c, plainColor) * alphaColor');
		}
	}

	function new() {}

	inline function changeID(id:Int) {
		if (id < 0)
			id = 0;
		if (id >= ATLAS_FRAMES.length)
			id = ATLAS_FRAMES.length - 1;
		var f = ATLAS_FRAMES[id];
		clipX = f.x + 1;
		clipY = f.y + 1;
		clipWidth = f.width - 2;
		clipHeight = f.height - 2;
		clipSizeX = f.width - 2;
		clipSizeY = f.height - 2;
		w = f.width;
		h = f.height;
		curID = id;
	}
}


@:publicFields
class GridBackgroundSprite implements Element {
	@posX var x:Float = 0.0;
	@posY var y:Float = 0.0;
	@sizeX var w:Float = 0.0;
	@sizeY var h:Float = 0.0;

	@texX var clipX:Int = 0;
	@texY var clipY:Int = 0;
	@texW var clipWidth:Int = 64;
	@texH var clipHeight:Int = 64;

	@texPosX var clipPosX:Int = 0;
	@texPosY var clipPosY:Int = 0;
	@custom @varying @texSizeX var clipSizeX:Int = 64;
	@custom @varying @texSizeY var clipSizeY:Int = 64;

	@color var c:Color = 0xFFFFFFFF;

	var OPTIONS = {texRepeatX: true, texRepeatY: true, blend: false};

	static inline var TILE_SIZE:Int = 64;

	static function init(program:CustomProgram, name:String, texture:Texture) {
		program.setTexture(texture, name, true);

		if (Main.current.upscale) {
			program.injectIntoFragmentShader(Shaders.UPSCALE_FRAGMENT_SHADER);
			program.setColorFormula('
                iconPixel(${name}_ID, vTexCoord, vec2(clipSizeX, 0.0), vec2(clipSizeY, 0.0))
            ');
		} else {
			program.injectIntoFragmentShader('
                vec4 getBgTexColor(int textureID, vec4 c)
                {
                    return getTextureColor(textureID, vTexCoord);
                }
            ');
			program.setColorFormula('getBgTexColor(${name}_ID, c)');
		}
	}

	function new() {}
}


@:publicFields
private class NoteskinEditorClipEditor {
	private inline static var MAX_KEYS = 64;

	var state:NoteskinEditor;

	public function new(state:NoteskinEditor) {
		this.state = state;
	}

	static function defaultClip():NoteskinReceptorProperties {
		return {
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
		};
	}

	function getBasicClipForState(clip:NoteskinReceptorProperties, editState:EditState):BasicNoteskinClip {
		return switch (editState) {
			case IDLE: clip.idle;
			case COLOR: clip.color;
			case PRESS: clip.press;
			case CONFIRM: clip.confirm;
			case HOLD_BODY: clip.holdBody;
			case HOLD_TAIL: clip.holdTail;
			default: clip.idle;
		}
	}

	function getIndexesForState(editState:EditState):Array<Int> {
		var cfg = state.currentConfig;
		return switch (editState) {
			case IDLE: cfg.idleIndexes;
			case COLOR: cfg.colorIndexes;
			case PRESS: cfg.pressIndexes;
			case CONFIRM: cfg.confirmIndexes;
			case HOLD_BODY: cfg.holdBodyIndexes;
			case HOLD_TAIL: cfg.holdTailIndexes;
			default: cfg.idleIndexes;
		};
	}

	function getClipIndexForReceptor(index:Int):Int {
		var idxArr = getIndexesForState(state.currentState);
		if (idxArr != null && index < idxArr.length) {
			return idxArr[index];
		}
		return index;
	}

	function getClipForIndex(index:Int):NoteskinReceptorProperties {
		var clips = state.noteskinData.clip;
		if (clips != null && index < clips.length) {
			return clips[index];
		}
		return defaultClip();
	}

	function updateClipInConfig(index:Int, editState:EditState, clip:BasicNoteskinClip) {
		var clips = state.noteskinData.clip;
		if (clips != null && index < clips.length) {
			var currentClip = clips[index];
			switch (editState) {
				case IDLE:
					currentClip.idle = clip;
				case COLOR:
					currentClip.color = clip;
				case PRESS:
					currentClip.press = clip;
				case CONFIRM:
					currentClip.confirm = clip;
				case HOLD_BODY:
					currentClip.holdBody = clip;
				case HOLD_TAIL:
					currentClip.holdTail = clip;
				default:
			}
		}
	}

	function getClipValue(clip:BasicNoteskinClip):Int {
		switch (state.selectedProperty) {
			case "clipX":
				return clip.clipX;
			case "clipY":
				return clip.clipY;
			case "clipW":
				return clip.clipW;
			case "clipH":
				return clip.clipH;
			case "offsX":
				return clip.offsX;
			case "offsY":
				return clip.offsY;
			case "clipIndex":
				var idxArr = getIndexesForState(state.currentState);
				if (idxArr != null && state.selectedIndex < idxArr.length) {
					return idxArr[state.selectedIndex];
				}
				return state.selectedIndex;
			case "rotation":
				return clip.rotation.toDegrees();
			default:
				return 0;
		}
	}

	function adjustSelectedValue(amount:Int) {
		if (state.spriteSheetMode)
			return;

		if (!isReceptorOnScreen(state.selectedIndex))
			return;

		if (state.selectedProperty == "clipIndex" && state.currentManiaIndex >= state.availableManiaConfigs.length) {
			trace('CLIPINDEX: Please back out of preview clip mania first, so that way you don\'t get a garbage render from it.');
			return;
		}

		var clipIndex = getClipIndexForReceptor(state.selectedIndex);
		var clip = getClipForIndex(clipIndex);
		var basicClip = getBasicClipForState(clip, state.currentState);

		var isClipIndexProperty = false;

		switch (state.selectedProperty) {
			case "clipX":
				basicClip.clipX -= amount;
			case "clipY":
				basicClip.clipY -= amount;
			case "clipW":
				basicClip.clipW += amount;
			case "clipH":
				basicClip.clipH += amount;
			case "offsX":
				basicClip.offsX += amount;
			case "offsY":
				basicClip.offsY += amount;
			case "clipIndex":
				isClipIndexProperty = true;
				var idxArr = getIndexesForState(state.currentState);
				if (idxArr == null) {
					idxArr = [];
					switch (state.currentState) {
						case IDLE: state.currentConfig.idleIndexes = idxArr;
						case COLOR: state.currentConfig.colorIndexes = idxArr;
						case PRESS: state.currentConfig.pressIndexes = idxArr;
						case CONFIRM: state.currentConfig.confirmIndexes = idxArr;
						case HOLD_BODY: state.currentConfig.holdBodyIndexes = idxArr;
						case HOLD_TAIL: state.currentConfig.holdTailIndexes = idxArr;
						default: state.currentConfig.idleIndexes = idxArr;
					}
				}
				while (idxArr.length <= state.selectedIndex) {
					idxArr.push(idxArr.length);
				}
				if (idxArr[state.selectedIndex] + amount >= MAX_KEYS) {
					idxArr[state.selectedIndex] = MAX_KEYS - 1;
					trace('CLIPINDEX: Max indexes reached. (attempted $MAX_KEYS+1)');
					return;
				}
				idxArr[state.selectedIndex] += amount;
				if (idxArr[state.selectedIndex] < 0) {
					idxArr[state.selectedIndex] = 0;
				}
				while (state.noteskinData.clip.length <= idxArr[state.selectedIndex] && state.noteskinData.clip.length < MAX_KEYS) {
					state.noteskinData.clip.push(defaultClip());
				}
				if (state.currentManiaIndex == state.availableManiaConfigs.length) {
					state.maxReceptors = state.noteskinData.clip.length;
					var fillIdx = [for (i in 0...state.noteskinData.clip.length) i];
					state.currentConfig.idleIndexes = fillIdx.copy();
					state.currentConfig.pressIndexes = fillIdx.copy();
					state.currentConfig.colorIndexes = fillIdx.copy();
					state.currentConfig.confirmIndexes = fillIdx.copy();
					state.currentConfig.holdBodyIndexes = fillIdx.copy();
					state.currentConfig.holdTailIndexes = fillIdx.copy();
				}
			case "rotation":
				if (amount > 0)
					basicClip.rotation = basicClip.rotation.next();
				else if (amount < 0)
					basicClip.rotation = basicClip.rotation.prev();
			default:
				state.selectedProperty = "clipX";
		}

		if (!isClipIndexProperty) {
			var currentClipIndex = getClipIndexForReceptor(state.selectedIndex);
			updateClipInConfig(currentClipIndex, state.currentState, basicClip);
		}

		state.renderer.updateReceptorVisuals();
		state.ui.updateInstructionsText();
	}

	function toggleProperty() {
		if (state.spriteSheetMode)
			return;
		var properties = getPropertiesForMode(state.editMode);
		var currentIndex = properties.indexOf(state.selectedProperty);
		state.selectedProperty = properties[(currentIndex + 1) % properties.length];
		state.ui.updateInstructionsText();
	}

	function getPropertiesForMode(mode:EditMode):Array<String> {
		return switch (mode) {
			case CLIP_POS: ["clipX", "clipY"];
			case CLIP_SIZE: ["clipW", "clipH"];
			case OFFSET: ["offsX", "offsY"];
			case CLIP_ID: ["clipIndex"];
			default: ["clipX", "clipY"];
		}
	}

	function adjustAxisValue(amount:Int, axis:String) {
		if (state.spriteSheetMode)
			return;

		var propertyToEdit:String;

		switch (state.editMode) {
			case CLIP_POS:
				propertyToEdit = axis == "X" ? "clipX" : "clipY";
			case CLIP_SIZE:
				propertyToEdit = axis == "X" ? "clipW" : "clipH";
			case OFFSET:
				propertyToEdit = axis == "X" ? "offsX" : "offsY";
			case CLIP_ID:
				state.selectedProperty = "clipIndex";
				adjustSelectedValue(amount);
				return;
			default:
				return;
		}

		state.selectedProperty = propertyToEdit;
		adjustSelectedValue(amount);
	}

	function toggleAxisProperty() {
		if (state.spriteSheetMode)
			return;

		var properties = getPropertiesForMode(state.editMode);
		if (properties.length <= 1)
			return;

		var currentAxis = state.selectedProperty.charAt(state.selectedProperty.length - 1);
		var newAxis = currentAxis == "X" ? "Y" : "X";
		var baseName = state.selectedProperty.substring(0, state.selectedProperty.length - 1);
		var newProperty = baseName + newAxis;

		if (properties.indexOf(newProperty) != -1) {
			state.selectedProperty = newProperty;
		} else {
			state.selectedProperty = properties[0];
		}

		state.ui.updateInstructionsText();
	}

	function selectNextIndex() {
		state.selectedIndex = (state.selectedIndex + 1) % state.maxReceptors;
		if (state.spriteSheetMode) {
			state.spritesheetSelectedIndex = state.selectedIndex;
		}
		state.renderer.updateReceptorVisuals();
		state.ui.updateInstructionsText();
	}

	function selectPreviousIndex() {
		state.selectedIndex = (state.selectedIndex - 1 + state.maxReceptors) % state.maxReceptors;
		if (state.spriteSheetMode) {
			state.spritesheetSelectedIndex = state.selectedIndex;
		}
		state.renderer.updateReceptorVisuals();
		state.ui.updateInstructionsText();
	}

	function toggleState(increment:Int) {
		if (state.spriteSheetMode) {
			if (increment > 0)
				selectNextIndex();
			else
				selectPreviousIndex();
			return;
		}
		var newState:Int = state.currentState + increment;
		if (newState < 0)
			newState = 5;
		if (newState >= 6)
			newState = 0;
		state.renderer.updateReceptorState(newState);
	}

	function toggleStateEqual(currentState:EditState) {
		if (state.spriteSheetMode) {
			return;
		}
		var newState:Int = currentState;
		if (newState < 0)
			newState = 5;
		if (newState >= 6)
			newState = 0;
		state.renderer.updateReceptorState(currentState);
	}

	function getStateName(editState:EditState):String {
		return switch (editState) {
			case IDLE: "IDLE";
			case COLOR: "COLOR";
			case PRESS: "PRESS";
			case CONFIRM: "CONFIRM";
			case HOLD_BODY: "SUST. NOTE";
			case HOLD_TAIL: "SUST. TAIL";
			default: "unknown";
		}
	}

	function toggleEditMode() {
		if (state.spriteSheetMode)
			return;

		state.editMode = (state.editMode + 1) % 5;

		if (state.editMode != GLOBAL_TRANSFORM) {
			state.globalScaleMode = false;
		}

		checkInvalidClipIDPlace();

		switch (state.editMode) {
			case CLIP_POS:
				if (state.selectedProperty == "clipW" || state.selectedProperty == "clipH" || state.selectedProperty == "offsX"
					|| state.selectedProperty == "offsY" || state.selectedProperty == "clipIndex")
					state.selectedProperty = "clipX";
			case CLIP_SIZE:
				if (state.selectedProperty == "clipX" || state.selectedProperty == "clipY" || state.selectedProperty == "offsX"
					|| state.selectedProperty == "offsY" || state.selectedProperty == "clipIndex")
					state.selectedProperty = "clipW";
			case OFFSET:
				if (state.selectedProperty == "clipX" || state.selectedProperty == "clipY" || state.selectedProperty == "clipW"
					|| state.selectedProperty == "clipH" || state.selectedProperty == "clipIndex")
					state.selectedProperty = "offsX";
			case CLIP_ID:
				if (state.selectedProperty == "clipX" || state.selectedProperty == "clipY" || state.selectedProperty == "clipW"
					|| state.selectedProperty == "clipH" || state.selectedProperty == "offsX" || state.selectedProperty == "offsY")
					state.selectedProperty = "clipIndex";
			case GLOBAL_TRANSFORM:
				state.selectedProperty = "global";
		}
		state.ui.updateInstructionsText();
	}

	function setEditMode(idx:Int) {
		if (state.spriteSheetMode)
			return;
		if (idx < 0 || idx > 4)
			return;

		state.editMode = idx;
		if (state.editMode != GLOBAL_TRANSFORM) {
			state.globalScaleMode = false;
		}
		checkInvalidClipIDPlace();

		switch (state.editMode) {
			case CLIP_POS:
				state.selectedProperty = "clipX";
			case CLIP_SIZE:
				state.selectedProperty = "clipW";
			case OFFSET:
				state.selectedProperty = "offsX";
			case CLIP_ID:
				state.selectedProperty = "clipIndex";
			case GLOBAL_TRANSFORM:
				state.selectedProperty = "global";
		}

		state.ui.updateInstructionsText();
	}

	function checkInvalidClipIDPlace() {
		if (state.editMode == CLIP_ID && state.currentManiaIndex >= state.availableManiaConfigs.length) {
			trace('CLIPINDEX: Please back out of preview clip mania first for this mode, that way you don\'t render garbage data.');
			state.editMode = GLOBAL_TRANSFORM;
			state.selectedProperty = "global";
			state.ui.updateInstructionsText();
		}
	}

	function getEditModeName(mode:EditMode):String {
		return switch (mode) {
			case CLIP_POS: "Position (clipX/Y)";
			case CLIP_SIZE: "Size (clipW/H)";
			case OFFSET: "Offset (offsX/Y)";
			case CLIP_ID: "Clip Index";
			case GLOBAL_TRANSFORM: "Thanks for playing";
			default: "Unknown";
		}
	}

	function getEditModeColor(mode:EditMode):String {
		return switch (mode) {
			case CLIP_POS: "#M6#";
			case CLIP_SIZE: "#M4#";
			case OFFSET: "#M7#";
			case CLIP_ID: "#M8#";
			default: "#M5#";
		}
	}

	function getSelectedNote():Note {
		if (state.strumline == null || state.selectedIndex >= state.strumline.length)
			return null;
		return state.strumline.receptors[state.selectedIndex].note;
	}

	function getSelectedClip():BasicNoteskinClip {
		var clipIndex = getClipIndexForReceptor(state.selectedIndex);
		var clip = getClipForIndex(clipIndex);
		return getBasicClipForState(clip, state.currentState);
	}

	function rotateCurrentClip(direction:Int) {
		if (state.spriteSheetMode)
			return;

		var clipIndex = getClipIndexForReceptor(state.selectedIndex);
		var clip = getClipForIndex(clipIndex);

		var newRotation:TextureRotation = if (direction > 0) clip.holdBody.rotation.next() else clip.holdBody.rotation.prev();

		clip.holdBody.rotation = newRotation;
		clip.holdTail.rotation = newRotation;

		updateClipInConfig(clipIndex, HOLD_BODY, clip.holdBody);
		updateClipInConfig(clipIndex, HOLD_TAIL, clip.holdTail);
		state.renderer.updateSustainVisuals();
		state.ui.updateInstructionsText();
	}

	function rotateSustainSprite(receptorIndex:Int, degrees:Float) {
		if (state.spriteSheetMode)
			return;
		if (receptorIndex < 0 || receptorIndex >= state.maxReceptors)
			return;

		while (state.sustainRotations.length <= receptorIndex) {
			state.sustainRotations.push(0.0);
		}

		state.sustainRotations[receptorIndex] += degrees;

		if (receptorIndex < state.sustainSprites.length) {
			var s = state.sustainSprites[receptorIndex];
			if (s != null) {
				s.r = state.sustainRotations[receptorIndex];
				if (NoteskinEditor.sustainBuf != null) {
					NoteskinEditor.sustainBuf.updateElement(s);
					NoteskinEditor.sustainBuf.update();
				}
			}
		}

		state.ui.updateInstructionsText();
	}

	function findReceptorAt(mouseX:Float, mouseY:Float):Int {
		if (state.strumline == null)
			return -1;
		var scale = state.currentConfig.scale;
		for (i in 0...state.strumline.length) {
			var note = state.strumline.receptors[i].note;
			var clip = state.clipEditor.getClipForIndex(state.clipEditor.getClipIndexForReceptor(i));
			var basicClip = state.clipEditor.getBasicClipForState(clip, state.currentState);
			var sx = note.x + basicClip.offsX * scale;
			var sy = note.y + basicClip.offsY * scale;
			var sw = note.clipWidth * scale;
			var sh = note.clipHeight * scale;
			if (mouseX >= sx && mouseX <= sx + sw && mouseY >= sy && mouseY <= sy + sh) {
				return i;
			}
		}
		return -1;
	}

	function isReceptorOnScreen(index:Int):Bool {
		if (state.strumline == null || index < 0 || index >= state.strumline.length)
			return false;
		var note = state.strumline.receptors[index].note;
		if (note == null)
			return false;
		var scale = state.currentConfig.scale;
		var sw = note.clipWidth * scale;
		var sh = note.clipHeight * scale;
		return (note.x + sw > 0 && note.x < Main.INITIAL_WIDTH && note.y + sh > 0 && note.y < Main.INITIAL_HEIGHT);
	}

	function toggleSpritesheetMode() {
		state.spriteSheetMode = !state.spriteSheetMode;
		if (state.spriteSheetMode) {
			state.spritesheetSelectedIndex = state.selectedIndex;
		} else {
			state.spritesheetSelectedIndex = -1;
			state.inputHandler.setCursor(MouseCursor.ARROW);
		}
		state.renderer.updateReceptorVisuals();
		state.ui.updateInstructionsText();
	}
}


@:publicFields
private class NoteskinEditorManiaManager {
	var state:NoteskinEditor;

	public function new(state:NoteskinEditor) {
		this.state = state;
	}

	static function makeManiaConfig(keyCount:Int, gap:Int = 112, scale:Float = 1.0):NoteskinConfig {
		var idx = [for (i in 0...keyCount) i];
		return {
			offsetX: 0,
			offsetY: 0,
			gap: gap,
			scale: scale,
			idleIndexes: idx.copy(),
			pressIndexes: idx.copy(),
			colorIndexes: idx.copy(),
			confirmIndexes: idx.copy(),
			holdBodyIndexes: idx.copy(),
			holdTailIndexes: idx.copy()
		};
	}

	function ensureClipsForReceptors(minCount:Int) {
		var clips = state.noteskinData.clip;
		while (clips.length < minCount) {
			clips.push(NoteskinEditorClipEditor.defaultClip());
		}
	}

	function finalizeImport(foundConfig:NoteskinConfig, keyCount:Int, entries:Array<{
		group:String,
		clipType:String,
		x:Int,
		y:Int,
		w:Int,
		h:Int,
		offsX:Int,
		offsY:Int
	}>, receptorNames:Array<String>, label:String) {
		state.availableManiaConfigs = state.noteskinData.configMania.copy();
		fillMissingManias(keyCount);
		sortManiasByKeyCount();

		var newIndex = state.availableManiaConfigs.indexOf(foundConfig);
		if (newIndex != -1) {
			state.currentManiaIndex = newIndex;
			state.currentConfig = state.availableManiaConfigs[newIndex];
		} else {
			state.currentConfig = foundConfig;
		}
		updateMaxReceptorsFromConfig();

		if (state.selectedIndex >= state.maxReceptors) {
			state.selectedIndex = state.maxReceptors - 1;
		}

		state.renderer.createReceptors();
		state.renderer.createSustains();
		state.renderer.updateReceptorVisuals();
		if (state.showSustainPreview)
			state.renderer.updateSustainVisuals();
		state.ui.updateInstructionsText();

		trace('$label import complete: ${entries.length} entries, $keyCount receptors (${receptorNames.join(", ")})');
	}

	static function applyClipTypeData(clip:NoteskinReceptorProperties, clipType:String, clipData:BasicNoteskinClip) {
		switch (clipType) {
			case "idle":
				clip.idle = clipData;
			case "press":
				clip.press = clipData;
			case "confirm":
				clip.confirm = clipData;
			case "color":
				clip.color = clipData;
			case "holdBody":
				clip.holdBody = clipData;
			case "holdTail":
				clip.holdTail = clipData;
			default:
		}
	}

	static function parseSubTextureElement(elem:Xml):{
		x:Int,
		y:Int,
		w:Int,
		h:Int,
		offsX:Int,
		offsY:Int
	} {
		var sx = Std.parseInt(elem.get("x"));
		var sy = Std.parseInt(elem.get("y"));
		var sw = Std.parseInt(elem.get("width"));
		var sh = Std.parseInt(elem.get("height"));
		if (sx == null || sy == null || sw == null || sh == null)
			return null;

		var sox = Std.parseInt(elem.get("frameX"));
		var soy = Std.parseInt(elem.get("frameY"));
		return {
			x: sx,
			y: sy,
			w: sw,
			h: sh,
			offsX: sox != null ? sox : 0,
			offsY: soy != null ? soy : 0
		};
	}

	static function trimSparrowFrameSuffix(name:String):String {
		var trimmed = name.toLowerCase();
		if (trimmed.length > 4)
			trimmed = trimmed.substring(0, trimmed.length - 4);
		if (trimmed.length > 0 && trimmed.charAt(trimmed.length - 1) == " ")
			trimmed = trimmed.substring(0, trimmed.length - 1);
		return trimmed;
	}

	function loadNoteskin(skinName:String) {
		state.currentSkinName = skinName;
		var skinFolder = 'assets/images/noteskins/$skinName';

		try {
			var dataPath = Paths.asset('$skinFolder/data.json');
			if (!FileSystem.exists(dataPath)) {
				createDefaultDataJson(skinFolder);
			}

			var managerHandle = NoteskinManager.get(skinName);
			if (managerHandle != null) {
				var wasLoaded = managerHandle.loaded;
				if (!wasLoaded) {
					trace('loadNoteskin: handle for "$skinName" not loaded — retrying');
					managerHandle.loadTexture();
				}
				state.noteskinHandle = managerHandle;

				if (managerHandle.loaded && !wasLoaded) {
					trace('loadNoteskin: "$skinName" now loaded -> unit=${managerHandle.texUnit}, slot=${managerHandle.texSlot} — re-binding');
					if (NoteskinEditor.noteProg != null)
						managerHandle.setProgramsTexture(NoteskinEditor.noteProg);
					if (NoteskinEditor.sustainProg != null)
						managerHandle.setProgramsTexture(NoteskinEditor.sustainProg);
				} else if (!managerHandle.loaded) {
					trace('loadNoteskin: WARNING — "$skinName" STILL not loaded; will fall back to texUnit=0');
				}
				trace('loadNoteskin: "$skinName" -> unit=${managerHandle.texUnit}, slot=${managerHandle.texSlot}, loaded=${managerHandle.loaded}');
			} else {
				state.noteskinHandle = new NoteskinHandle(skinName);
				if (!state.noteskinHandle.loaded) {
					state.noteskinHandle.loadTexture();
				}
				if (state.noteskinHandle.loaded) {
					if (NoteskinEditor.noteProg != null)
						state.noteskinHandle.setProgramsTexture(NoteskinEditor.noteProg);
					if (NoteskinEditor.sustainProg != null)
						state.noteskinHandle.setProgramsTexture(NoteskinEditor.sustainProg);
				}
				trace('loadNoteskin (unmanaged): "$skinName" -> unit=${state.noteskinHandle.texUnit}, slot=${state.noteskinHandle.texSlot}, loaded=${state.noteskinHandle.loaded}');
			}
			state.noteskinData = state.noteskinHandle.data;

			state.availableManiaConfigs = state.noteskinData.configMania != null ? state.noteskinData.configMania.copy() : [];

			if (state.availableManiaConfigs.length == 0) {
				for (k in 1...5) {
					state.availableManiaConfigs.push(makeManiaConfig(k));
				}
			}

			var clips = state.noteskinData.clip;
			var totalClips = clips != null ? clips.length : 0;
			var highestManiaKeys = 0;
			var existingKeyCounts:Array<Int> = [];
			for (cfg in state.availableManiaConfigs) {
				if (cfg.idleIndexes != null) {
					if (cfg.idleIndexes.length > highestManiaKeys)
						highestManiaKeys = cfg.idleIndexes.length;
					existingKeyCounts.push(cfg.idleIndexes.length);
				}
			}
			var targetKeys = Std.int(Math.max(totalClips, highestManiaKeys));
			if (targetKeys > 0) {
				for (k in 1...targetKeys + 1) {
					if (existingKeyCounts.indexOf(k) == -1) {
						state.availableManiaConfigs.push(makeManiaConfig(k));
					}
				}
				sortManiasByKeyCount();
				while (clips.length < targetKeys) {
					clips.push(NoteskinEditorClipEditor.defaultClip());
				}
			}

			state.currentManiaIndex = Std.int(Math.min(state.currentManiaIndex, state.availableManiaConfigs.length - 1));
			if (state.currentManiaIndex < 0)
				state.currentManiaIndex = 0;
			state.currentConfig = state.availableManiaConfigs[state.currentManiaIndex];

			updateMaxReceptorsFromConfig();

			if (state.selectedIndex >= state.maxReceptors) {
				state.selectedIndex = state.maxReceptors - 1;
			}
		} catch (e) {
			trace('Failed to load noteskin $skinName: $e');
			createDefaultNoteskin();
		}
	}

	function switchNoteskin() {
		var skinNames = NoteskinManager.currentLoadedNoteskins.keys;
		if (skinNames == null || skinNames.length == 0) {
			trace('SWITCH_NOTESKIN: no skins loaded — nothing to switch to.');
			return;
		}

		var currentIdx = skinNames.indexOf(state.currentSkinName);
		var nextIdx = currentIdx + 1;
		if (nextIdx >= skinNames.length)
			nextIdx = 0;
		var nextSkin = skinNames[nextIdx];

		if (nextSkin == state.currentSkinName && skinNames.length == 1) {
			trace('SWITCH_NOTESKIN: only one skin loaded, nothing to switch to.');
			return;
		}

		Main.current.playScrollSound();

		state.noteskinHandle = null;

		loadNoteskin(nextSkin);

		if (state.noteskinHandle != null) {
			trace('SWITCH_NOTESKIN: about to createReceptors with texUnit=${state.noteskinHandle.texUnit}, loaded=${state.noteskinHandle.loaded}');
		}

		state.spriteSheetMode = false;
		state.spritesheetSelectedIndex = -1;
		state.showSustainPreview = false;
		state.sustainRotations = [];
		state.previewScrollOffset = 0;
		state.isPreviewScrolling = false;
		state.selectedIndex = 0;
		state.currentState = IDLE;
		state.editMode = CLIP_POS;
		state.selectedProperty = "clipX";
		state.globalScaleMode = false;

		state.renderer.createReceptors();
		state.renderer.updateReceptorVisuals();
		if (state.showSustainPreview)
			state.renderer.updateSustainVisuals();
		state.ui.updateInstructionsText();

		trace('SWITCH_NOTESKIN: now editing "$nextSkin"');
	}

	function createDefaultDataJson(skinFolder:String) {
		try {
			var defaultData = {
				name: "default",
				sparrowImg: "sheet.png",
				configMania: [makeManiaConfig(4)],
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

			var jsonStr = Json.stringify(defaultData, null, "  ");
			var dataPath = Paths.asset('$skinFolder/data.json');
			Sys_Fili.saveContent(dataPath, jsonStr);
			trace('Created default data.json at $dataPath');
		} catch (e) {
			trace('Failed to create default data.json: $e');
		}
	}

	function updateMaxReceptorsFromConfig() {
		var idxArr = state.currentConfig.idleIndexes;
		if (idxArr != null && idxArr.length > 0) {
			state.maxReceptors = idxArr.length;
		} else {
			state.maxReceptors = 4;
		}
	}

	function generateManiaFromClips():NoteskinConfig {
		var clipCount = state.noteskinData.clip != null ? state.noteskinData.clip.length : 0;
		return makeManiaConfig(clipCount, 114);
	}

	function saveNoteskin() {
		try {
			state.noteskinData.configMania = state.availableManiaConfigs;

			var skinFolder = 'assets/images/noteskins/${state.currentSkinName}';
			var dataPath = Paths.asset('$skinFolder/data.json');
			var jsonStr = haxe.Json.stringify(state.noteskinData, null, "  ");
			Sys_Fili.saveContent(dataPath, jsonStr);

			trace('Noteskin saved to $dataPath');
		} catch (e) {
			trace('Failed to save noteskin: $e');
		}
	}

	function switchMania(direction:Int) {
		if (state.availableManiaConfigs.length == 0)
			return;

		var totalManias = state.availableManiaConfigs.length + 1;
		var newIndex = state.currentManiaIndex + direction;
		if (newIndex < 0)
			newIndex = totalManias - 1;
		if (newIndex >= totalManias)
			newIndex = 0;

		state.currentManiaIndex = newIndex;

		state.previewScrollOffset = 0;
		state.isPreviewScrolling = false;

		if (state.currentManiaIndex < state.availableManiaConfigs.length) {
			state.currentConfig = state.availableManiaConfigs[state.currentManiaIndex];
		} else {
			state.currentConfig = generateManiaFromClips();
		}

		updateMaxReceptorsFromConfig();

		ensureClipsForReceptors(state.maxReceptors);

		if (state.selectedIndex >= state.maxReceptors) {
			state.selectedIndex = state.maxReceptors - 1;
		}
		if (state.spritesheetSelectedIndex >= state.maxReceptors) {
			state.spritesheetSelectedIndex = state.maxReceptors - 1;
		}

		state.renderer.createReceptors();
		state.renderer.updateReceptorVisuals();
		state.ui.updateInstructionsText();

		var modeName = state.currentManiaIndex >= state.availableManiaConfigs.length ? "Preview All Clips" : '${state.maxReceptors}K';
	}

	function removePopupBackground() {
		if (state.popupBackground != null) {
			NoteskinEditor.gridBuf.removeElement(state.popupBackground);
			state.popupBackground = null;
		}
	}

	function removeInstructionsBackground() {
		if (state.instructionsBackground != null) {
			NoteskinEditor.gridBuf.removeElement(state.instructionsBackground);
			state.instructionsBackground = null;
		}
	}

	function createNewMania() {
		state.createManiaPopupActive = true;
		state.createManiaInput = "";
		state.createManiaError = "";
		state.createManiaKeyCount = 0;

		Main.current.playScrollSound();

		removePopupBackground();
		removeInstructionsBackground();
	}

	function createDefaultNoteskin() {
		state.noteskinData = NoteskinHandle.defaultData();
		state.availableManiaConfigs = state.noteskinData.configMania.copy();
		state.currentManiaIndex = Std.int(Math.min(state.currentManiaIndex, state.availableManiaConfigs.length - 1));
		if (state.currentManiaIndex < 0)
			state.currentManiaIndex = 0;
		state.currentConfig = state.availableManiaConfigs[state.currentManiaIndex];
		updateMaxReceptorsFromConfig();

		ensureClipsForReceptors(state.maxReceptors);
	}

	function confirmCreateMania() {
		var keyCount = Std.parseInt(state.createManiaInput);
		if (keyCount == null || keyCount <= 0 || keyCount > 64) {
			state.createManiaError = "Please enter a valid number between 0 and 64";
			return;
		}

		for (config in state.availableManiaConfigs) {
			if (config.idleIndexes != null && config.idleIndexes.length == keyCount) {
				state.createManiaError = 'Mania with $keyCount keys already exists!';
				return;
			}
		}

		var newMania = makeManiaConfig(keyCount);

		state.availableManiaConfigs.push(newMania);

		fillMissingManias(keyCount);
		sortManiasByKeyCount();

		var newIndex = state.availableManiaConfigs.indexOf(newMania);
		if (newIndex != -1) {
			state.currentManiaIndex = newIndex;
			state.currentConfig = state.availableManiaConfigs[state.currentManiaIndex];
			updateMaxReceptorsFromConfig();

			ensureClipsForReceptors(state.maxReceptors);

			state.renderer.createReceptors();
			state.renderer.updateReceptorVisuals();
			state.ui.updateInstructionsText();
		}

		Main.current.playCancelSound();

		state.createManiaPopupActive = false;
		state.createManiaInput = "";
		state.createManiaError = "";

		if (NoteskinEditor.instructionsText != null) {
			NoteskinEditor.instructionsText.alpha = 0;
		}
		if (state.popupBackground != null) {
			NoteskinEditor.gridBuf.removeElement(state.popupBackground);
			state.popupBackground = null;
			NoteskinEditor.gridBuf.update();
		}

		state.ui.updateInstructionsText();
	}

	function fillMissingManias(maxKeys:Int) {
		var existingKeyCounts:Array<Int> = [];
		for (config in state.availableManiaConfigs) {
			if (config.idleIndexes != null) {
				existingKeyCounts.push(config.idleIndexes.length);
			}
		}

		for (i in 1...maxKeys) {
			if (existingKeyCounts.indexOf(i) != -1)
				continue;

			var newMania = makeManiaConfig(i);

			state.availableManiaConfigs.push(newMania);

			sortManiasByKeyCount();

			var newIndex = state.availableManiaConfigs.indexOf(newMania);
			if (newIndex != -1) {
				state.currentManiaIndex = newIndex;
				state.currentConfig = state.availableManiaConfigs[state.currentManiaIndex];
				updateMaxReceptorsFromConfig();

				ensureClipsForReceptors(state.maxReceptors);

				state.renderer.createReceptors();
				state.renderer.updateReceptorVisuals();
				state.ui.updateInstructionsText();
			}
		}
	}

	function cancelCreateMania() {
		state.createManiaPopupActive = false;
		state.createManiaInput = "";
		state.createManiaError = "";

		Main.current.playScrollSound();

		if (NoteskinEditor.instructionsText != null) {
			NoteskinEditor.instructionsText.alpha = 0;
		}
		removePopupBackground();
		NoteskinEditor.gridBuf.update();
	}

	function openConfirmationPopup(type:ConfirmationPopupType) {
		state.confirmationPopupType = type;

		removePopupBackground();
		removeInstructionsBackground();

		var label = switch (type) {
			case SAVE: 'Save Noteskin';
			case IMPORT_VANILLA: 'Import Vanilla Atlas';
			case IMPORT_LETTERED: 'Import Lettered Atlas';
			case SWITCH_NOTESKIN: 'Switch Noteskin';
			case EXIT: 'Exit Noteskin Editor';
			default: 'Confirm';
		}
	}

	function confirmConfirmationPopup() {
		switch (state.confirmationPopupType) {
			case SAVE:
				saveNoteskin();
			case IMPORT_VANILLA:
				importFromAtlas();
			case IMPORT_LETTERED:
				importFromAtlas18K();
			case SWITCH_NOTESKIN:
				switchNoteskin();
			case EXIT:
				Main.switchState(EDITOR_MENU);
			default:
		}

		var label = switch (state.confirmationPopupType) {
			case SAVE: 'Save Noteskin';
			case IMPORT_VANILLA: 'Import Vanilla Atlas';
			case IMPORT_LETTERED: 'Import Lettered Atlas';
			case SWITCH_NOTESKIN: 'Switch Noteskin';
			case EXIT: 'Exit Noteskin Editor';
			default: '';
		}

		closeConfirmationPopup(false);
	}

	function cancelConfirmationPopup() {
		var label = switch (state.confirmationPopupType) {
			case SAVE: 'Save Noteskin';
			case IMPORT_VANILLA: 'Import Vanilla Atlas';
			case IMPORT_LETTERED: 'Import Lettered Atlas';
			case SWITCH_NOTESKIN: 'Switch Noteskin';
			case EXIT: 'Exit Noteskin Editor';
			default: '';
		}

		Main.current.playCancelSound();

		closeConfirmationPopup();
	}

	function closeConfirmationPopup(playSound:Bool = false) {
		state.confirmationPopupType = NONE;

		if (NoteskinEditor.instructionsText != null) {
			NoteskinEditor.instructionsText.alpha = 0;
		}
		removePopupBackground();
		NoteskinEditor.gridBuf.update();

		if (playSound)
			Main.current.playCancelSound();

		state.ui.updateInstructionsText();
	}

	function sortManiasByKeyCount() {
		var seenKeyCounts:Array<Int> = [];
		var uniqueManias:Array<NoteskinConfig> = [];

		for (config in state.availableManiaConfigs) {
			if (config.idleIndexes != null) {
				var keyCount = config.idleIndexes.length;
				if (seenKeyCounts.indexOf(keyCount) == -1) {
					seenKeyCounts.push(keyCount);
					uniqueManias.push(config);
				}
			}
		}

		state.availableManiaConfigs = uniqueManias;
		state.availableManiaConfigs.sort(function(a:NoteskinConfig, b:NoteskinConfig) {
			var lenA = a.idleIndexes != null ? a.idleIndexes.length : 0;
			var lenB = b.idleIndexes != null ? b.idleIndexes.length : 0;
			return lenA - lenB;
		});
	}

	function adjustGap(amount:Int) {
		if (state.currentConfig == null)
			return;
		state.currentConfig.gap += amount;
		if (state.currentConfig.gap < 1)
			state.currentConfig.gap = 1;
		if (state.currentConfig.gap > 500)
			state.currentConfig.gap = 500;

		state.renderer.createReceptors();
		state.renderer.updateReceptorVisuals();
		state.ui.updateInstructionsText();
	}



	static function allTermsPresent(haystack:String, terms:Array<String>):Bool {
		var lower = haystack.toLowerCase();
		for (t in terms) {
			if (lower.indexOf(t.toLowerCase()) == -1)
				return false;
		}
		return true;
	}

	function importFromAtlas() {
		var skinFolder = 'assets/images/noteskins/${state.currentSkinName}';
		var pngName = state.noteskinData.sparrowImg;
		var dotIdx = pngName.lastIndexOf(".");
		var prefix = dotIdx > 0 ? pngName.substring(0, dotIdx) : pngName;
		var xmlPath = Paths.asset('$skinFolder/$prefix.xml');

		if (!FileSystem.exists(xmlPath)) {
			trace('Atlas XML not found: $xmlPath');
			return;
		}

		try {
			var xmlContent = Sys_Fili.getContent(xmlPath);
			var xml = Xml.parse(xmlContent);
			var root = xml.firstElement();
			if (root == null) {
				trace('Atlas XML has no root element');
				return;
			}

			var vanillaDirOrder = ["left", "down", "up", "right"];

			var colorToDir = new Map<String, String>();
			colorToDir.set("purple", "left");
			colorToDir.set("blue", "down");
			colorToDir.set("green", "up");
			colorToDir.set("red", "right");

			var knownColors = ["purple", "blue", "green", "red", "yellow", "pink", "orange", "cyan", "white"];
			var knownDirs = ["left", "down", "up", "right"];


			var entries:Array<{
				group:String,
				clipType:String,
				x:Int,
				y:Int,
				w:Int,
				h:Int,
				offsX:Int,
				offsY:Int
			}> = [];
			var seenKeys = new Map<String, Bool>();

			for (elem in root.elements()) {
				if (elem.nodeName != "SubTexture")
					continue;

				var name = elem.get("name");
				if (name == null)
					continue;

				var parsed = parseSubTextureElement(elem);
				if (parsed == null)
					continue;

				var trimmed = trimSparrowFrameSuffix(name);
				if (trimmed.length == 0)
					continue;


				var clipType:String = null;
				var groupKeyword:String = null;

				if (trimmed.startsWith("arrow")) {
					var dirPart = trimmed.substring(5);
					if (dirPart.startsWith(" "))
						dirPart = dirPart.substring(1);
					for (d in knownDirs) {
						if (dirPart == d) {
							clipType = "idle";
							groupKeyword = d;
							break;
						}
					}
				}

				if (clipType == null) {
					for (d in knownDirs) {
						if (allTermsPresent(trimmed, [d, "confirm"])) {
							clipType = "confirm";
							groupKeyword = d;
							break;
						}
					}
				}

				if (clipType == null) {
					for (d in knownDirs) {
						if (allTermsPresent(trimmed, [d, "press"])) {
							clipType = "press";
							groupKeyword = d;
							break;
						}
					}
				}

				if (clipType == null) {
					var foundColor:String = null;
					for (c in knownColors) {
						if (trimmed.indexOf(c) != -1) {
							foundColor = c;
							break;
						}
					}
					if (foundColor == null && trimmed.indexOf("pruple") != -1)
						foundColor = "pruple";

					if (foundColor != null) {
						if (allTermsPresent(trimmed, ["hold", "piece"])) {
							clipType = "holdBody";
							groupKeyword = foundColor;
						} else if (allTermsPresent(trimmed, ["hold", "end"]) || allTermsPresent(trimmed, ["end", "hold"])) {
							clipType = "holdTail";
							groupKeyword = foundColor;
						} else if (trimmed == foundColor) {
							clipType = "color";
							groupKeyword = foundColor;
						}
					}
				}

				if (clipType == null || groupKeyword == null)
					continue;

				if (groupKeyword == "pruple")
					groupKeyword = "purple";

				var dedupKey = groupKeyword + ":" + clipType;
				if (seenKeys.exists(dedupKey))
					continue;
				seenKeys.set(dedupKey, true);

				entries.push({
					group: groupKeyword,
					clipType: clipType,
					x: parsed.x,
					y: parsed.y,
					w: parsed.w,
					h: parsed.h,
					offsX: parsed.offsX,
					offsY: parsed.offsY
				});
			}

			if (entries.length == 0) {
				trace('No valid SubTexture entries found in $xmlPath');
				return;
			}


			var dirGroupsFound:Array<String> = [];
			for (d in vanillaDirOrder) {
				for (e in entries) {
					if (e.group == d) {
						dirGroupsFound.push(d);
						break;
					}
				}
			}

			var colorGroupsFound:Array<String> = [];
			for (c in knownColors) {
				for (e in entries) {
					if (e.group == c) {
						colorGroupsFound.push(c);
						break;
					}
				}
			}

			var receptorNames = dirGroupsFound.length > 0 ? dirGroupsFound : colorGroupsFound;

			var keyCount = receptorNames.length;
			if (keyCount == 0) {
				trace('No receptor groups found in $xmlPath');
				return;
			}

			state.noteskinData.clip = [];
			ensureClipsForReceptors(keyCount);
			var clips = state.noteskinData.clip;

			var groupToReceptor = new Map<String, Int>();
			for (i in 0...receptorNames.length)
				groupToReceptor.set(receptorNames[i], i);

			var colorToReceptor = new Map<String, Int>();
			for (c in colorGroupsFound) {
				var targetDir = colorToDir.get(c);
				if (targetDir != null) {
					var ri = groupToReceptor.get(targetDir);
					if (ri != null)
						colorToReceptor.set(c, ri);
				}
			}

			for (entry in entries) {
				var receptorIndex = groupToReceptor.get(entry.group);
				if (receptorIndex == null)
					receptorIndex = colorToReceptor.get(entry.group);
				if (receptorIndex == null)
					continue;

				var clipData:BasicNoteskinClip = {
					clipX: entry.x,
					clipY: entry.y,
					clipW: entry.w,
					clipH: entry.h,
					offsX: entry.offsX,
					offsY: entry.offsY,
					rotation: TextureRotation.POS0
				};

				var clip = clips[receptorIndex];
				switch (entry.clipType) {
					case "idle":
						clip.idle = clipData;
					case "press":
						clip.press = clipData;
					case "confirm":
						clip.confirm = clipData;
					case "color":
						clip.color = clipData;
					case "holdBody":
						clip.holdBody = clipData;
					case "holdTail":
						clip.holdTail = clipData;
					default:
				}

				trace('Imported: ${entry.group} ${entry.clipType} [receptor $receptorIndex] (${entry.x}, ${entry.y}, ${entry.w}, ${entry.h}) offs(${entry.offsX}, ${entry.offsY})');
			}

			var configs = state.noteskinData.configMania;
			var foundConfig:NoteskinConfig = null;
			for (cfg in configs) {
				if (cfg.idleIndexes != null && cfg.idleIndexes.length == keyCount) {
					foundConfig = cfg;
					break;
				}
			}
			if (foundConfig == null) {
				foundConfig = makeManiaConfig(keyCount);
				configs.push(foundConfig);
				trace('Created new mania config for $keyCount keys');
			}

			finalizeImport(foundConfig, keyCount, entries, receptorNames, 'Vanilla');
			if (dirGroupsFound.length > 0) {
				trace('Direction groups: ${dirGroupsFound.join(", ")}');
				if (colorGroupsFound.length > 0)
					trace('Color groups: ${colorGroupsFound.join(", ")}');
			} else {
				trace('Groups: ${receptorNames.join(", ")}');
			}
		} catch (e) {
			trace('Failed to import vanilla atlas: $e');
		}
	}



	function importFromAtlas18K() {
		var skinFolder = 'assets/images/noteskins/${state.currentSkinName}';
		var pngName = state.noteskinData.sparrowImg;
		var dotIdx = pngName.lastIndexOf(".");
		var prefix = dotIdx > 0 ? pngName.substring(0, dotIdx) : pngName;
		var xmlPath = Paths.asset('$skinFolder/$prefix.xml');

		if (!FileSystem.exists(xmlPath)) {
			trace('Atlas XML not found: $xmlPath');
			return;
		}

		try {
			var xmlContent = Sys_Fili.getContent(xmlPath);
			var xml = Xml.parse(xmlContent);
			var root = xml.firstElement();
			if (root == null) {
				trace('Atlas XML has no root element');
				return;
			}


			var entries:Array<{
				group:String,
				clipType:String,
				x:Int,
				y:Int,
				w:Int,
				h:Int,
				offsX:Int,
				offsY:Int
			}> = [];
			var seen = new Map<String, Bool>();

			for (elem in root.elements()) {
				if (elem.nodeName != "SubTexture")
					continue;

				var name = elem.get("name");
				if (name == null)
					continue;

				var parsed = parseSubTextureElement(elem);
				if (parsed == null)
					continue;

				var trimmed = trimSparrowFrameSuffix(name);
				if (trimmed.length == 0)
					continue;

				var firstChar = trimmed.charAt(0);
				if (firstChar < 'a' || firstChar > 'z')
					continue;

				var sp = trimmed.indexOf(" ");
				if (sp == -1 && trimmed.length > 1)
					continue;
				if (sp != -1 && sp != 1)
					continue;

				var group = firstChar;

				var rest = (sp != -1) ? trimmed.substring(sp + 1) : "";
				var clipType:String;
				if (rest == "confirm")
					clipType = "confirm";
				else if (rest == "hold")
					clipType = "holdBody";
				else if (rest == "press")
					clipType = "press";
				else if (rest == "tail")
					clipType = "holdTail";
				else
					clipType = "idle";

				var dedupeKey = group + ":" + clipType;
				if (seen.exists(dedupeKey))
					continue;
				seen.set(dedupeKey, true);

				entries.push({
					group: group,
					clipType: clipType,
					x: parsed.x,
					y: parsed.y,
					w: parsed.w,
					h: parsed.h,
					offsX: parsed.offsX,
					offsY: parsed.offsY
				});
			}

			if (entries.length == 0) {
				trace('No valid SubTexture entries found in $xmlPath');
				return;
			}


			var groupSet = new Map<String, Bool>();
			for (e in entries)
				groupSet.set(e.group, true);
			var receptorNames = [for (g in groupSet.keys()) g];
			receptorNames.sort(function(a:String, b:String):Int {
				if (a < b)
					return -1;
				if (a > b)
					return 1;
				return 0;
			});

			var keyCount = receptorNames.length;

			state.noteskinData.clip = [];
			ensureClipsForReceptors(keyCount);
			var clips = state.noteskinData.clip;

			var groupToReceptor = new Map<String, Int>();
			for (i in 0...receptorNames.length)
				groupToReceptor.set(receptorNames[i], i);

			for (entry in entries) {
				var receptorIndex = groupToReceptor.get(entry.group);
				if (receptorIndex == null)
					continue;

				var clipData:BasicNoteskinClip = {
					clipX: entry.x,
					clipY: entry.y,
					clipW: entry.w,
					clipH: entry.h,
					offsX: entry.offsX,
					offsY: entry.offsY,
					rotation: TextureRotation.POS0
				};

				applyClipTypeData(clips[receptorIndex], entry.clipType, clipData);

				trace('Imported: ${entry.group} ${entry.clipType} [receptor $receptorIndex] (${entry.x}, ${entry.y}, ${entry.w}, ${entry.h}) offs(${entry.offsX}, ${entry.offsY})');
			}

			var configs = state.noteskinData.configMania;
			var foundConfig:NoteskinConfig = null;
			for (cfg in configs) {
				if (cfg.idleIndexes != null && cfg.idleIndexes.length == keyCount) {
					foundConfig = cfg;
					break;
				}
			}
			if (foundConfig == null) {
				foundConfig = makeManiaConfig(keyCount);
				configs.push(foundConfig);
				trace('Created new mania config for $keyCount keys');
			}

			finalizeImport(foundConfig, keyCount, entries, receptorNames, 'Lettered');
		} catch (e) {
			trace('Failed to import lettered atlas: $e');
		}
	}
}


@:publicFields
private class NoteskinEditorRenderer {
	var state:NoteskinEditor;

	var receptorPosScratch:{x:Float, y:Float} = {x: 0.0, y: 0.0};
	var lastReceptorStrumline:Strumline;
	var lastReceptorHandle:NoteskinHandle;
	var lastReceptorTexUnit:Int = -1;
	var lastReceptorTexSlot:Int = -1;
	var lastReceptorState:EditState = IDLE;
	var lastReceptorScale:Float = -1.0;
	var lastReceptorSheetMode:Bool = false;
	var lastReceptorSelectedIndex:Int = -1;
	var lastSustainArray:Array<Sustain>;
	var lastSustainHandle:NoteskinHandle;
	var lastSustainTexUnit:Int = -1;
	var lastSustainTexSlot:Int = -1;
	var lastSustainTexW:Int = -1;
	var lastSustainTexH:Int = -1;
	var lastSustainTexSlotsX:Int = -1;
	var lastSustainPreview:Bool = false;

	public function new(state:NoteskinEditor) {
		this.state = state;
	}


	static function initStaticBuffers() {
		try {
			if (NoteskinEditor.backgroundBuf == null) {
				NoteskinEditor.backgroundBuf = new Buffer<GridBackgroundSprite>(4, 4, true);
			}
			if (NoteskinEditor.backgroundProg == null) {
				NoteskinEditor.backgroundProg = new CustomProgram(NoteskinEditor.backgroundBuf);

				var tileSize = GridBackgroundSprite.TILE_SIZE;
				var darkR = 18, darkG = 18, darkB = 24;
				var lightR = 35, lightG = 35, lightB = 48;
				var gridBytes = haxe.io.Bytes.alloc(tileSize * tileSize * 4);
				for (py in 0...tileSize) {
					for (px in 0...tileSize) {
						var idx = (py * tileSize + px) * 4;
						var isDark = ((px & 1) + (py & 1)) != 1;
						gridBytes.set(idx, isDark ? darkR : lightR);
						gridBytes.set(idx + 1, isDark ? darkG : lightG);
						gridBytes.set(idx + 2, isDark ? darkB : lightB);
						gridBytes.set(idx + 3, 255);
					}
				}

				var gridTexData = new TextureData(tileSize, tileSize, TextureFormat.RGBA);
				gridTexData.bytes = gridBytes;
				var gridTex = new Texture(tileSize, tileSize, null, {
					format: TextureFormat.RGBA,
					powerOfTwo: true,
					smoothExpand: false,
					smoothShrink: false
				});
				gridTex.setData(gridTexData);
				NoteskinEditor.backgroundTexture = gridTex;
				TextureSystem.pool.set(NoteskinEditor.BACKGROUND_TEXTURE_NAME, gridTex);

				GridBackgroundSprite.init(NoteskinEditor.backgroundProg, NoteskinEditor.BACKGROUND_TEXTURE_NAME, gridTex);
			}

			if (NoteskinEditor.receptorGridBuf == null) {
				NoteskinEditor.receptorGridBuf = new Buffer<RepeatSprite>(16, 16, true);
			}
			if (NoteskinEditor.receptorGridProg == null) {
				NoteskinEditor.receptorGridProg = new CustomProgram(NoteskinEditor.receptorGridBuf);
			}

			if (NoteskinEditor.gridBuf == null) {
				NoteskinEditor.gridBuf = new Buffer<RepeatSprite>(16, 16, true);
			}
			if (NoteskinEditor.gridProg == null) {
				NoteskinEditor.gridProg = new CustomProgram(NoteskinEditor.gridBuf);
			}
		} catch (e) {
			trace('Failed to init static buffers: $e');
		}
	}

	static function initStaticRendering(handle:NoteskinHandle) {
		if (NoteskinManager.textureCache == null) {
			NoteskinManager.init();
		}

		handle.loadTexture();

		if (NoteskinEditor.noteBuf == null) {
			NoteskinEditor.noteBuf = new Buffer<Note>(16, 16, true);
		}
		if (NoteskinEditor.noteProg == null) {
			NoteskinEditor.noteProg = new CustomProgram(NoteskinEditor.noteBuf);
			Note.init(NoteskinEditor.noteProg);
			handle.setProgramsTexture(NoteskinEditor.noteProg);
			handle.setProgramsNoteShader(NoteskinEditor.noteProg);
		}

		if (NoteskinEditor.sustainBuf == null) {
			NoteskinEditor.sustainBuf = new Buffer<Sustain>(16, 16, true);
		}
		if (NoteskinEditor.sustainProg == null) {
			NoteskinEditor.sustainProg = new CustomProgram(NoteskinEditor.sustainBuf);
			Sustain.init(NoteskinEditor.sustainProg);
			handle.setProgramsTexture(NoteskinEditor.sustainProg);
			handle.setProgramsSustainShader(NoteskinEditor.sustainProg);
		}
	}

	static function initStaticGUISprites() {
		if (NoteskinEditor.guiTextureLoaded)
			return;

		try {
			var guiTexPath = 'assets/images/noteskins/gui_buttons.png';
			var guiTexPathFull = Paths.asset(guiTexPath);
			if (!FileSystem.exists(guiTexPathFull)) {
				trace('GUI buttons texture not found, skipping GUI sprites');
				return;
			}

			TextureSystem.createTexture(NoteskinEditor.GUI_TEXTURE_NAME, guiTexPath, false, true);
			var guiTex = TextureSystem.getTexture(NoteskinEditor.GUI_TEXTURE_NAME);
			if (guiTex == null) {
				trace('Failed to create GUI texture via TextureSystem');
				return;
			}

			NoteskinEditor.guiTexture = guiTex;
			NoteskinEditor.guiSpriteBuf = new Buffer<NoteskinGUISprite>(32, 32, true);
			NoteskinEditor.guiSpriteProg = new CustomProgram(NoteskinEditor.guiSpriteBuf);
			NoteskinGUISprite.init(NoteskinEditor.guiSpriteProg, NoteskinEditor.GUI_TEXTURE_NAME, guiTex);

			NoteskinEditor.guiTextureLoaded = true;
			trace('GUI sprite buffer initialized (${guiTex.width}x${guiTex.height})');
		} catch (e) {
			trace('Failed to init GUI sprites: $e');
		}
	}

	static function initStaticGridSprites() {
		if (NoteskinEditor.backgroundSprites.length > 0)
			return;
		if (NoteskinEditor.backgroundBuf == null)
			return;

		var tileSize = GridBackgroundSprite.TILE_SIZE;
		var S:Float = Main.INITIAL_WIDTH;
		if (Main.INITIAL_HEIGHT > S)
			S = Main.INITIAL_HEIGHT;
		S = Math.ceil(S);

		var bx = [0.0, -S, 0.0, -S];
		var by = [0.0, 0.0, -S, -S];
		for (i in 0...4) {
			var spr = new GridBackgroundSprite();
			spr.x = bx[i];
			spr.y = by[i];
			spr.w = S;
			spr.h = S;
			spr.clipWidth = tileSize;
			spr.clipHeight = tileSize;
			spr.clipSizeX = tileSize;
			spr.clipSizeY = tileSize;
			NoteskinEditor.backgroundSprites.push(spr);
			NoteskinEditor.backgroundBuf.addElement(spr);
		}
	}

	static function initStaticTexts(display:Display) {
		if (NoteskinEditor.saveButtonText == null) {
			NoteskinEditor.saveButtonText = TextPool.acquire("SAVE_NOTESKIN_BTN", 0, 0, display, "SAVE NOTESKIN", "vcr");
			NoteskinEditor.saveButtonText.scale = 0.5;
			NoteskinEditor.saveButtonText.alpha = 0;
		}

		if (NoteskinEditor.importButtonText == null) {
			NoteskinEditor.importButtonText = TextPool.acquire("IMPORT_ATLAS_BTN", 0, 0, display, "IMPORT VANILLA XML", "vcr");
			NoteskinEditor.importButtonText.scale = 0.5;
			NoteskinEditor.importButtonText.alpha = 0;
		}

		if (NoteskinEditor.importButton18KText == null) {
			NoteskinEditor.importButton18KText = TextPool.acquire("IMPORT_ATLAS_18K_BTN", 0, 0, display, "IMPORT LETTERED XML", "vcr");
			NoteskinEditor.importButton18KText.scale = 0.5;
			NoteskinEditor.importButton18KText.alpha = 0;
		}

		if (NoteskinEditor.switchNoteskinButtonText == null) {
			NoteskinEditor.switchNoteskinButtonText = TextPool.acquire("SWITCH_NOTESKIN_BTN", 0, 0, display, "SWITCH NOTESKIN", "vcr");
			NoteskinEditor.switchNoteskinButtonText.scale = 0.5;
			NoteskinEditor.switchNoteskinButtonText.alpha = 0;
		}

		if (NoteskinEditor.guiStateText == null) {
			NoteskinEditor.guiStateText = TextPool.acquire("GUI_STATE_READOUT", 0, 0, display, "", "vcr");
			NoteskinEditor.guiStateText.scale = NoteskinEditorUI.STATE_SCALE;
			NoteskinEditor.guiStateText.alpha = 0;
			NoteskinEditor.guiStateText.multiline = true;
			NoteskinEditor.guiStateText.alignment = RIGHT;
			NoteskinEditor.guiStateText.spacerPercent = -0.15;
			NoteskinEditor.guiStateText.outlineColor = Color.BLACK;
			NoteskinEditor.guiStateText.outlineSize = 1;
			NoteskinEditor.guiStateText.setMarkerPairs(NoteskinEditorUI.MARKERS);
		}

		if (NoteskinEditor.instructionsText == null) {
			NoteskinEditor.instructionsText = TextPool.acquire("NOTESKIN_EDITOR_INSTRUCTIONS", 0, 0, display, "", "vcr");
			NoteskinEditor.instructionsText.scale = 0.7;
			NoteskinEditor.instructionsText.alpha = 0;
			NoteskinEditor.instructionsText.multiline = true;
			NoteskinEditor.instructionsText.alignment = LEFT;
			NoteskinEditor.instructionsText.spacerPercent = -0.1;
			NoteskinEditor.instructionsText.outlineColor = Color.BLACK;
			NoteskinEditor.instructionsText.outlineSize = 1;
			NoteskinEditor.instructionsText.setMarkerPairs(NoteskinEditorUI.MARKERS);
		}
	}

	static function initStaticReceptors(state:NoteskinEditor) {
		if (state.strumline != null) {
			for (i in 0...state.strumline.length) {
				NoteskinEditor.noteBuf.removeElement(state.strumline.receptors[i].note);
			}
		}

		var gap = state.currentConfig.gap != 0 ? state.currentConfig.gap : 112;
		var offsetX = state.currentConfig.offsetX;
		var offsetY = state.currentConfig.offsetY;
		var scale = state.currentConfig.scale;
		var pos = state.renderer.getReceptorPosition(0, gap, offsetX, offsetY);

		var inPreviewMode = state.currentManiaIndex >= state.availableManiaConfigs.length;
		if (inPreviewMode) {
			var previewCfg = state.currentConfig;
			var freshConfigs = state.availableManiaConfigs.copy();
			freshConfigs.push(previewCfg);
			state.noteskinHandle.data.configMania = freshConfigs;
		} else {
			state.noteskinHandle.data.configMania = state.availableManiaConfigs.copy();
		}

		state.strumline = new Strumline(Std.int(pos.x), Std.int(pos.y), state.noteskinHandle, gap, scale, state.maxReceptors, null);

		if (!inPreviewMode) {
			var maniaIdx = state.currentManiaIndex;
			if (state.noteskinHandle.data.configMania != null && maniaIdx < state.noteskinHandle.data.configMania.length) {
				state.strumline.applyNoteskinProperties(state.noteskinHandle, maniaIdx);
			}
		}

		for (i in 0...state.strumline.length) {
			var notePos = state.renderer.getReceptorPosition(i, gap, offsetX, offsetY);
			var note = state.strumline.receptors[i].note;
			note.x = Std.int(notePos.x);
			note.y = Std.int(notePos.y);

			state.renderer.applyClipToNote(note, state.currentState);

			if (state.currentManiaIndex >= state.availableManiaConfigs.length) {
				note.initialAlpha = 0.9;
			}
		}

		state.strumline.draw(NoteskinEditor.noteBuf);
		state.renderer.createSustains();
	}


	static function showPrograms(display:CustomDisplay) {
		if (NoteskinEditor.backgroundProg != null && !NoteskinEditor.backgroundProg.isIn(display))
			display.addProgram(NoteskinEditor.backgroundProg);
		if (NoteskinEditor.receptorGridProg != null && !NoteskinEditor.receptorGridProg.isIn(display))
			display.addProgram(NoteskinEditor.receptorGridProg);
		if (NoteskinEditor.noteProg != null && !NoteskinEditor.noteProg.isIn(display))
			display.addProgram(NoteskinEditor.noteProg);
		if (NoteskinEditor.sustainProg != null && !NoteskinEditor.sustainProg.isIn(display))
			display.addProgram(NoteskinEditor.sustainProg);
		if (NoteskinEditor.gridProg != null && !NoteskinEditor.gridProg.isIn(display))
			display.addProgram(NoteskinEditor.gridProg);
		if (NoteskinEditor.guiSpriteProg != null && !NoteskinEditor.guiSpriteProg.isIn(display))
			display.addProgram(NoteskinEditor.guiSpriteProg);
	}

	static function hidePrograms(display:CustomDisplay) {
		if (NoteskinEditor.backgroundProg != null && NoteskinEditor.backgroundProg.isIn(display))
			display.removeProgram(NoteskinEditor.backgroundProg);
		if (NoteskinEditor.receptorGridProg != null && NoteskinEditor.receptorGridProg.isIn(display))
			display.removeProgram(NoteskinEditor.receptorGridProg);
		if (NoteskinEditor.noteProg != null && NoteskinEditor.noteProg.isIn(display))
			display.removeProgram(NoteskinEditor.noteProg);
		if (NoteskinEditor.sustainProg != null && NoteskinEditor.sustainProg.isIn(display))
			display.removeProgram(NoteskinEditor.sustainProg);
		if (NoteskinEditor.gridProg != null && NoteskinEditor.gridProg.isIn(display))
			display.removeProgram(NoteskinEditor.gridProg);
		if (NoteskinEditor.guiSpriteProg != null && NoteskinEditor.guiSpriteProg.isIn(display))
			display.removeProgram(NoteskinEditor.guiSpriteProg);
	}


	function createGrid() {
		try {
			if (NoteskinEditor.backgroundBuf == null) {
				NoteskinEditor.backgroundBuf = new Buffer<GridBackgroundSprite>(4, 4, true);
			}
			if (NoteskinEditor.backgroundProg == null) {
				NoteskinEditor.backgroundProg = new CustomProgram(NoteskinEditor.backgroundBuf);
				var tileSize = GridBackgroundSprite.TILE_SIZE;
				var darkR = 18, darkG = 18, darkB = 24;
				var lightR = 35, lightG = 35, lightB = 48;
				var gridBytes = haxe.io.Bytes.alloc(tileSize * tileSize * 4);
				for (py in 0...tileSize) {
					for (px in 0...tileSize) {
						var idx = (py * tileSize + px) * 4;
						var isDark = ((px & 1) + (py & 1)) != 1;
						var r = isDark ? darkR : lightR;
						var g = isDark ? darkG : lightG;
						var b = isDark ? darkB : lightB;
						gridBytes.set(idx, r);
						gridBytes.set(idx + 1, g);
						gridBytes.set(idx + 2, b);
						gridBytes.set(idx + 3, 255);
					}
				}

				var gridTexData = new TextureData(tileSize, tileSize, TextureFormat.RGBA);
				gridTexData.bytes = gridBytes;
				var gridTex = new Texture(tileSize, tileSize, null, {
					format: TextureFormat.RGBA,
					powerOfTwo: true,
					smoothExpand: false,
					smoothShrink: false
				});
				gridTex.setData(gridTexData);
				NoteskinEditor.backgroundTexture = gridTex;
				TextureSystem.pool.set(NoteskinEditor.BACKGROUND_TEXTURE_NAME, gridTex);

				GridBackgroundSprite.init(NoteskinEditor.backgroundProg, NoteskinEditor.BACKGROUND_TEXTURE_NAME, gridTex);
			}


			if (NoteskinEditor.receptorGridBuf == null) {
				NoteskinEditor.receptorGridBuf = new Buffer<RepeatSprite>(16, 16, true);
			}
			if (NoteskinEditor.receptorGridProg == null) {
				NoteskinEditor.receptorGridProg = new CustomProgram(NoteskinEditor.receptorGridBuf);
			}

			if (NoteskinEditor.gridBuf == null) {
				NoteskinEditor.gridBuf = new Buffer<RepeatSprite>(16, 16, true);
			}
			if (NoteskinEditor.gridProg == null) {
				NoteskinEditor.gridProg = new CustomProgram(NoteskinEditor.gridBuf);
			}
		} catch (e) {
			trace('Failed to create grid: $e');
		}
	}

	function updateGridPosition() {
		var gap = state.currentConfig.gap != 0 ? state.currentConfig.gap : 112;
		var offsetX = state.currentConfig.offsetX;
		var offsetY = state.currentConfig.offsetY;
		var scale = state.currentConfig.scale;

		var pooled = state.gridSprites;
		var buf = NoteskinEditor.receptorGridBuf;
		var count = 0;

		for (i in 0...state.maxReceptors) {
			if (state.strumline == null || i >= state.strumline.length)
				break;

			var receptor = state.strumline.receptors[i].note;
			var clipIndex = state.clipEditor.getClipIndexForReceptor(i);
			var clip = state.clipEditor.getClipForIndex(clipIndex);
			var basicClip = state.clipEditor.getBasicClipForState(clip, state.currentState);

			var gx = Math.round(receptor.x + (basicClip.offsX * scale));
			var gy = Math.round(receptor.y + (basicClip.offsY * scale));
			var gw = Math.round(basicClip.clipW * scale);
			var gh = Math.round(basicClip.clipH * scale);

			if (state.spriteSheetMode && i == state.spritesheetSelectedIndex) {
				gx += Math.round(NoteskinEditor.SPRITESHEET_VIEW_OFFSET * scale);
				gy += Math.round(NoteskinEditor.SPRITESHEET_VIEW_OFFSET * scale);
			}

			var gridSprite = count < pooled.length ? pooled[count] : null;
			if (gridSprite == null) {
				gridSprite = new RepeatSprite(gx, gy, gw, gh);
				gridSprite.c.setFloatRGB(0, 1, 1);
				gridSprite.c.aF = 0.125;
				gridSprite.c.luminanceF = 0.125;
				pooled.push(gridSprite);
				buf.addElement(gridSprite);
			} else if (gridSprite.x != gx || gridSprite.y != gy || gridSprite.w != gw || gridSprite.h != gh) {
				gridSprite.x = gx;
				gridSprite.y = gy;
				gridSprite.w = gw;
				gridSprite.h = gh;
				buf.updateElement(gridSprite);
			}
			count++;
		}

		while (pooled.length > count) {
			buf.removeElement(pooled.pop());
		}

		NoteskinEditor.receptorGridBuf.update();
	}

	function initRendering() {
		if (NoteskinManager.textureCache == null) {
			NoteskinManager.init();
		}

		state.noteskinHandle.loadTexture();

		if (NoteskinEditor.noteBuf == null) {
			NoteskinEditor.noteBuf = new Buffer<Note>(16, 16, true);
		}
		if (NoteskinEditor.noteProg == null) {
			NoteskinEditor.noteProg = new CustomProgram(NoteskinEditor.noteBuf);
			Note.init(NoteskinEditor.noteProg);
			state.noteskinHandle.setProgramsTexture(NoteskinEditor.noteProg);
			state.noteskinHandle.setProgramsNoteShader(NoteskinEditor.noteProg);
		}

		if (NoteskinEditor.sustainBuf == null) {
			NoteskinEditor.sustainBuf = new Buffer<Sustain>(16, 16, true);
		}
		if (NoteskinEditor.sustainProg == null) {
			NoteskinEditor.sustainProg = new CustomProgram(NoteskinEditor.sustainBuf);
			Sustain.init(NoteskinEditor.sustainProg);
			state.noteskinHandle.setProgramsTexture(NoteskinEditor.sustainProg);
			state.noteskinHandle.setProgramsSustainShader(NoteskinEditor.sustainProg);
		}
	}

	function initGUISprites() {
		if (NoteskinEditor.guiTextureLoaded)
			return;

		try {
			var guiTexPath = 'assets/images/noteskins/gui_buttons.png';
			var guiTexPathFull = Paths.asset(guiTexPath);
			if (!FileSystem.exists(guiTexPathFull)) {
				trace('GUI buttons texture not found, skipping GUI sprites');
				return;
			}
			TextureSystem.createTexture(NoteskinEditor.GUI_TEXTURE_NAME, guiTexPath, false, true);
			var guiTex = TextureSystem.getTexture(NoteskinEditor.GUI_TEXTURE_NAME);
			if (guiTex == null) {
				trace('Failed to create GUI texture via TextureSystem');
				return;
			}
			NoteskinEditor.guiTexture = guiTex;

			NoteskinEditor.guiSpriteBuf = new Buffer<NoteskinGUISprite>(32, 32, true);
			NoteskinEditor.guiSpriteProg = new CustomProgram(NoteskinEditor.guiSpriteBuf);
			NoteskinGUISprite.init(NoteskinEditor.guiSpriteProg, NoteskinEditor.GUI_TEXTURE_NAME, guiTex);


			NoteskinEditor.guiTextureLoaded = true;
		} catch (e) {
			trace('Failed to init GUI sprites: $e');
		}
	}

	function createImportButton() {
		var btnH = NoteskinEditor.IMPORT_BUTTON_HEIGHT;
		var btnSaveW = NoteskinEditor.SAVE_BUTTON_WIDTH;
		var btn4W = NoteskinEditor.IMPORT_BUTTON_WIDTH;
		var btn18W = NoteskinEditor.IMPORT_BUTTON_18K_WIDTH;
		var btnSwitchW = NoteskinEditor.SWITCH_NOTESKIN_BUTTON_WIDTH;
		var totalW = btnSaveW + 4 + btn4W + 4 + btn18W + 4 + btnSwitchW;
		var margin = 4;

		var btnY = Main.INITIAL_HEIGHT - btnH - margin;
		var rowX = 4 + margin;

		var btnSaveX = rowX;
		state.saveButtonBox = new RepeatSprite(btnSaveX, btnY, btnSaveW, btnH);
		state.saveButtonBox.c = 0x000088FF;
		state.saveButtonBox.c.aF = 0.85;
		NoteskinEditor.gridBuf.addElement(state.saveButtonBox);

		NoteskinEditor.saveButtonText.x = btnSaveX + 6;
		NoteskinEditor.saveButtonText.y = btnY + 9;
		NoteskinEditor.saveButtonText.addProgram();

		var btn4X = rowX + btnSaveW + 4;
		state.importButtonBox = new RepeatSprite(btn4X, btnY, btn4W, btnH);
		state.importButtonBox.c = 0x000000FF;
		state.importButtonBox.c.aF = 0.75;
		NoteskinEditor.gridBuf.addElement(state.importButtonBox);

		NoteskinEditor.importButtonText.x = btn4X + 6;
		NoteskinEditor.importButtonText.y = btnY + 9;
		NoteskinEditor.importButtonText.addProgram();

		var btn18X = rowX + btnSaveW + 4 + btn4W + 4;
		state.importButton18KBox = new RepeatSprite(btn18X, btnY, btn18W, btnH);
		state.importButton18KBox.c = 0x000000FF;
		state.importButton18KBox.c.aF = 0.75;
		NoteskinEditor.gridBuf.addElement(state.importButton18KBox);

		NoteskinEditor.importButton18KText.x = btn18X + 6;
		NoteskinEditor.importButton18KText.y = btnY + 9;
		NoteskinEditor.importButton18KText.addProgram();

		var btnSwitchX = rowX + btnSaveW + 4 + btn4W + 4 + btn18W + 4;
		state.switchNoteskinButtonBox = new RepeatSprite(btnSwitchX, btnY, btnSwitchW, btnH);
		state.switchNoteskinButtonBox.c = 0x220044FF;
		state.switchNoteskinButtonBox.c.aF = 0.85;
		NoteskinEditor.gridBuf.addElement(state.switchNoteskinButtonBox);

		NoteskinEditor.switchNoteskinButtonText.x = btnSwitchX + 6;
		NoteskinEditor.switchNoteskinButtonText.y = btnY + 9;
		NoteskinEditor.switchNoteskinButtonText.addProgram();
	}

	static inline var PREVIEW_COLS:Int = 6;

	function clampPreviewScroll() {
		if (!isPreviewMania() || state.maxReceptors == 0) {
			state.previewScrollOffset = 0;
			return;
		}
		var gap = state.currentConfig.gap != 0 ? state.currentConfig.gap : 112;
		var totalRows = Math.ceil(state.maxReceptors / PREVIEW_COLS);
		var centerY = Main.INITIAL_HEIGHT / 2.36;
		var halfContent = ((totalRows - 1) / 2.0) * gap;

		var maxScroll = halfContent - centerY + (gap * 0.5);
		var minScroll = Main.INITIAL_HEIGHT - centerY - halfContent - (gap * 1.7);

		if (maxScroll < 0)
			maxScroll = 0;
		if (minScroll > 0)
			minScroll = 0;

		if (state.previewScrollOffset > maxScroll)
			state.previewScrollOffset = maxScroll;
		if (state.previewScrollOffset < minScroll)
			state.previewScrollOffset = minScroll;
	}

	function isPreviewMania():Bool {
		return state.currentManiaIndex >= state.availableManiaConfigs.length;
	}

	function getReceptorPosition(i:Int, gap:Float, offsetX:Float, offsetY:Float):{x:Float, y:Float} {
		if (isPreviewMania()) {
			var col = i % PREVIEW_COLS;
			var row = Math.floor(i / PREVIEW_COLS);
			var totalRows = Math.ceil(state.maxReceptors / PREVIEW_COLS);
			var receptorsInThisRow = Math.min(PREVIEW_COLS, state.maxReceptors - row * PREVIEW_COLS);
			var startX = (Main.INITIAL_WIDTH - (receptorsInThisRow * gap)) / 2 + offsetX;
			var centerY = Main.INITIAL_HEIGHT / 2.36 + offsetY;
			var rowHeight = gap;
			receptorPosScratch.x = startX + (col * gap);
			receptorPosScratch.y = centerY + (row - (totalRows - 1) / 2) * rowHeight + state.previewScrollOffset;
		} else {
			var startX = (Main.INITIAL_WIDTH - (state.maxReceptors * gap)) / 2 + offsetX;
			receptorPosScratch.x = startX + (i * gap);
			receptorPosScratch.y = Main.INITIAL_HEIGHT / 1.4 + offsetY;
		}
		return receptorPosScratch;
	}

	function createReceptors() {
		if (state.strumline != null) {
			for (i in 0...state.strumline.length) {
				NoteskinEditor.noteBuf.removeElement(state.strumline.receptors[i].note);
			}
		}

		var gap = state.currentConfig.gap != 0 ? state.currentConfig.gap : 112;
		var offsetX = state.currentConfig.offsetX;
		var offsetY = state.currentConfig.offsetY;
		var scale = state.currentConfig.scale;
		var pos = getReceptorPosition(0, gap, offsetX, offsetY);

		var inPreviewMode = state.currentManiaIndex >= state.availableManiaConfigs.length;
		if (inPreviewMode) {
			var previewCfg = state.currentConfig;
			var freshConfigs = state.availableManiaConfigs.copy();
			freshConfigs.push(previewCfg);
			state.noteskinHandle.data.configMania = freshConfigs;
		} else {
			state.noteskinHandle.data.configMania = state.availableManiaConfigs.copy();
		}

		state.strumline = new Strumline(Std.int(pos.x), Std.int(pos.y), state.noteskinHandle, gap, scale, state.maxReceptors, null);

		if (!inPreviewMode) {
			var maniaIdx = state.currentManiaIndex;
			if (state.noteskinHandle.data.configMania != null && maniaIdx < state.noteskinHandle.data.configMania.length) {
				state.strumline.applyNoteskinProperties(state.noteskinHandle, maniaIdx);
			}
		}

		for (i in 0...state.strumline.length) {
			var notePos = getReceptorPosition(i, gap, offsetX, offsetY);
			var note = state.strumline.receptors[i].note;
			note.x = Std.int(notePos.x);
			note.y = Std.int(notePos.y);

			applyClipToNote(note, state.currentState);

			if (state.currentManiaIndex >= state.availableManiaConfigs.length) {
				note.initialAlpha = 0.9;
			}
		}

		state.strumline.draw(NoteskinEditor.noteBuf);

		createSustains();
	}



	function applyClipToNote(note:Note, editState:EditState) {
		var scale = state.currentConfig.scale;

		switch (editState) {
			case IDLE:
				note.reset();
			case COLOR:
				note.toNote();
			case PRESS:
				note.press();
			case CONFIRM:
				note.confirm();
			case HOLD_BODY, HOLD_TAIL:
				var clipIndex = state.clipEditor.getClipIndexForReceptor(note.id);
				var clip = state.clipEditor.getClipForIndex(clipIndex);
				var basicClip = state.clipEditor.getBasicClipForState(clip, editState);
				note.clipX = basicClip.clipX;
				note.clipY = basicClip.clipY;
				note.clipWidth = basicClip.clipW;
				note.clipHeight = basicClip.clipH;
				note.clipWidth = basicClip.clipW;
				note.clipHeight = basicClip.clipH;
				note.ox = basicClip.offsX;
				note.oy = basicClip.offsY;
			default:
		}

		note.scale = scale;
	}

	function resolveNoteClip(note:Note):BasicNoteskinClip {
		return switch (state.currentState) {
			case IDLE: NoteskinRuntimeHelper.getIdleClip(state.noteskinHandle, note.id, note.mania_for_clipruntimehelper);
			case COLOR: NoteskinRuntimeHelper.getColorClip(state.noteskinHandle, note.id, note.mania_for_clipruntimehelper);
			case PRESS: NoteskinRuntimeHelper.getPressClip(state.noteskinHandle, note.id, note.mania_for_clipruntimehelper);
			case CONFIRM: NoteskinRuntimeHelper.getConfirmClip(state.noteskinHandle, note.id, note.mania_for_clipruntimehelper);
			case HOLD_BODY, HOLD_TAIL:
				var clipIndex = state.clipEditor.getClipIndexForReceptor(note.id);
				var clip = state.clipEditor.getClipForIndex(clipIndex);
				state.clipEditor.getBasicClipForState(clip, state.currentState);
			default: null;
		}
	}

	function noteClipChanged(note:Note, clip:BasicNoteskinClip):Bool {
		if (clip == null)
			return false;
		return note.clipX != clip.clipX || note.clipY != clip.clipY
			|| note.clipWidth != clip.clipW || note.clipHeight != clip.clipH
			|| note.ox != clip.offsX || note.oy != clip.offsY;
	}

	function updateGlobalTransform() {
		createReceptors();
		updateReceptorVisuals();
		state.ui.updateInstructionsText();
	}

	function updateReceptorVisuals() {
		if (state.strumline == null)
			return;

		var gap = state.currentConfig.gap != 0 ? state.currentConfig.gap : 112;
		var offsetX = state.currentConfig.offsetX;
		var offsetY = state.currentConfig.offsetY;
		var scale = state.currentConfig.scale;

		var handle = state.noteskinHandle;
		var rebuilt = lastReceptorStrumline != state.strumline;
		var texChanged = rebuilt
			|| handle != lastReceptorHandle
			|| (handle != null && (handle.texUnit != lastReceptorTexUnit || handle.texSlot != lastReceptorTexSlot));
		var stateChanged = lastReceptorState != state.currentState;
		var scaleChanged = lastReceptorScale != scale;
		var sheetModeChanged = lastReceptorSheetMode != state.spriteSheetMode;

		for (i in 0...state.strumline.length) {
			var note = state.strumline.receptors[i].note;

			var pos = getReceptorPosition(i, gap, offsetX, offsetY);
			note.x = Std.int(pos.x);
			note.y = Std.int(pos.y);

			var isSheetSel = state.spriteSheetMode && i == state.spritesheetSelectedIndex;
			var colorChanged = (i == state.selectedIndex) != (i == lastReceptorSelectedIndex);

			var restamp = texChanged || stateChanged || scaleChanged || sheetModeChanged || colorChanged;

			if (!restamp) {
				restamp = noteClipChanged(note, resolveNoteClip(note));
			}

			if (restamp) {
				note.setHandle(handle);

				if (isSheetSel) {
					var clipIndex = state.clipEditor.getClipIndexForReceptor(i);
					var clip = state.clipEditor.getClipForIndex(clipIndex);
					var basicClip = state.clipEditor.getBasicClipForState(clip, state.currentState);

					note.c = 0xFF66FFFF;
					note.initialAlpha = 0.5;

					var sheetW = state.noteskinHandle.texture.width;
					var sheetH = state.noteskinHandle.texture.height;
					note.clipX = basicClip.clipX - NoteskinEditor.SPRITESHEET_VIEW_OFFSET;
					note.clipY = basicClip.clipY - NoteskinEditor.SPRITESHEET_VIEW_OFFSET;
					note.clipWidth = sheetW + NoteskinEditor.SPRITESHEET_VIEW_OFFSET;
					note.clipHeight = sheetH + NoteskinEditor.SPRITESHEET_VIEW_OFFSET;
					note.clipWidth = sheetW + NoteskinEditor.SPRITESHEET_VIEW_OFFSET;
					note.clipHeight = sheetH + NoteskinEditor.SPRITESHEET_VIEW_OFFSET;
					note.ox = basicClip.offsX;
					note.oy = basicClip.offsY;
					note.x -= Math.round(NoteskinEditor.SPRITESHEET_VIEW_OFFSET * scale);
					note.y -= Math.round(NoteskinEditor.SPRITESHEET_VIEW_OFFSET * scale);
				} else {
					if (i == state.selectedIndex) {
						note.c = 0x00FFAAFF;
					} else {
						note.c = 0xFFFFFFFF;
					}
					note.initialAlpha = 1.0;
					applyClipToNote(note, state.currentState);
				}

				NoteskinEditor.noteBuf.updateElement(note);
			}
		}

		NoteskinEditor.noteBuf.update();
		lastReceptorStrumline = state.strumline;
		lastReceptorHandle = handle;
		if (handle != null) {
			lastReceptorTexUnit = handle.texUnit;
			lastReceptorTexSlot = handle.texSlot;
		}
		lastReceptorState = state.currentState;
		lastReceptorScale = scale;
		lastReceptorSheetMode = state.spriteSheetMode;
		lastReceptorSelectedIndex = state.selectedIndex;

		updateSustainVisuals();
		updateGridPosition();
		state.ui.updateInstructionsText();
	}

	function createSustains() {
		for (s in state.sustainSprites) {
			if (s != null)
				NoteskinEditor.sustainBuf.removeElement(s);
			if (s != null)
				NoteskinEditor.sustainPool.push(s);
		}
		state.sustainSprites = [];

		var gap = state.currentConfig.gap != 0 ? state.currentConfig.gap : 112;
		var offsetX = state.currentConfig.offsetX;
		var offsetY = state.currentConfig.offsetY;
		var scale = state.currentConfig.scale;

		for (i in 0...state.maxReceptors) {
			var pos = getReceptorPosition(i, gap, offsetX, offsetY);
			var bodyIdxArr = state.clipEditor.getIndexesForState(HOLD_BODY);
			var tailIdxArr = state.clipEditor.getIndexesForState(HOLD_TAIL);
			var bodyClip = state.clipEditor.getClipForIndex(bodyIdxArr[i]);
			var tailClip = state.clipEditor.getClipForIndex(tailIdxArr[i]);

			var sustain = NoteskinEditor.sustainPool.pop();
			if (sustain == null)
				sustain = new Sustain(Std.int(pos.x), Std.int(pos.y), 100, 30, state.noteskinHandle, -90, 1.0, 1.0, 0);
			else {
				sustain.setHandle(state.noteskinHandle);
				sustain.x = Std.int(pos.x);
				sustain.y = Std.int(pos.y);
			}
			sustain.mania_for_clipruntimehelper = state.maxReceptors;

			var idleIdxArr = state.clipEditor.getIndexesForState(IDLE);
			var idleClip = state.clipEditor.getClipForIndex(idleIdxArr[i]).idle;
			var idleDrawnW = idleClip.clipW * scale;
			var idleDrawnH = idleClip.clipH * scale;
			var xOffset = Std.int(idleClip.offsX * scale + idleDrawnW / 2);
			var yOffset = Std.int(idleClip.offsY * scale + idleDrawnH / 2);

			sustain.x += xOffset;
			sustain.y += yOffset;
			sustain.scale = scale;

			sustain.bodyX = bodyClip.holdBody.clipX;
			sustain.bodyY = bodyClip.holdBody.clipY;
			sustain.bodyW = bodyClip.holdBody.clipW;
			sustain.bodyH = bodyClip.holdBody.clipH;
			sustain.tailX = tailClip.holdTail.clipX;
			sustain.tailY = tailClip.holdTail.clipY;
			sustain.tailW = tailClip.holdTail.clipW;
			sustain.tailH = tailClip.holdTail.clipH;

			sustain.texRotation = bodyClip.holdBody.rotation.toDegrees();

			if (i < state.sustainRotations.length) {
				sustain.r = state.sustainRotations[i];
			} else {
				sustain.r = -90.0;
			}

			sustain.c.aF = 0.0;
			sustain.c.luminanceF = 0.0;

			state.sustainSprites.push(sustain);
			NoteskinEditor.sustainBuf.addElement(sustain);
		}
	}

	function updateSustainVisuals() {
		var gap = state.currentConfig.gap != 0 ? state.currentConfig.gap : 112;
		var offsetX = state.currentConfig.offsetX;
		var offsetY = state.currentConfig.offsetY;
		var scale = state.currentConfig.scale;

		var bodyIdxArr = state.clipEditor.getIndexesForState(HOLD_BODY);
		var tailIdxArr = state.clipEditor.getIndexesForState(HOLD_TAIL);
		var idleIdxArr = state.clipEditor.getIndexesForState(IDLE);

		var handle = state.noteskinHandle;
		var rebuilt = lastSustainArray != state.sustainSprites;
		var texChanged = rebuilt
			|| handle != lastSustainHandle
			|| (handle != null
				&& (handle.texUnit != lastSustainTexUnit
					|| handle.texSlot != lastSustainTexSlot
					|| (handle.texture != null
						&& (handle.texture.width != lastSustainTexW
							|| handle.texture.height != lastSustainTexH
							|| handle.texture.slotsX != lastSustainTexSlotsX))));
		var previewChanged = lastSustainPreview != state.showSustainPreview;

		for (i in 0...state.sustainSprites.length) {
			var sustain = state.sustainSprites[i];
			if (sustain == null)
				continue;

			var bodyClip = state.clipEditor.getClipForIndex(bodyIdxArr[i]);
			var tailClip = state.clipEditor.getClipForIndex(tailIdxArr[i]);

			if (texChanged || previewChanged) {
				sustain.setHandle(handle);
				sustain.c.aF = state.showSustainPreview ? 0.5 : 0.0;
				sustain.c.luminanceF = state.showSustainPreview ? 0.5 : 0.0;
				NoteskinEditor.sustainBuf.updateElement(sustain);
			}

			var texRot = bodyClip.holdBody.rotation.toDegrees();
			var sustainR = i < state.sustainRotations.length ? state.sustainRotations[i] : -90.0;
			if (sustain.bodyX != bodyClip.holdBody.clipX
				|| sustain.bodyY != bodyClip.holdBody.clipY
				|| sustain.bodyW != bodyClip.holdBody.clipW
				|| sustain.bodyH != bodyClip.holdBody.clipH
				|| sustain.tailX != tailClip.holdTail.clipX
				|| sustain.tailY != tailClip.holdTail.clipY
				|| sustain.tailW != tailClip.holdTail.clipW
				|| sustain.tailH != tailClip.holdTail.clipH
				|| sustain.texRotation != texRot
				|| sustain.scale != scale
				|| sustain.r != sustainR) {
				sustain.bodyX = bodyClip.holdBody.clipX;
				sustain.bodyY = bodyClip.holdBody.clipY;
				sustain.bodyW = bodyClip.holdBody.clipW;
				sustain.bodyH = bodyClip.holdBody.clipH;
				sustain.tailX = tailClip.holdTail.clipX;
				sustain.tailY = tailClip.holdTail.clipY;
				sustain.tailW = tailClip.holdTail.clipW;
				sustain.tailH = tailClip.holdTail.clipH;
				sustain.texRotation = texRot;
				sustain.scale = scale;
				sustain.r = sustainR;
			}

			var pos = getReceptorPosition(i, gap, offsetX, offsetY);
			var idleClip = state.clipEditor.getClipForIndex(idleIdxArr[i]).idle;
			var idleDrawnW = idleClip.clipW * scale;
			var idleDrawnH = idleClip.clipH * scale;
			var xOffset = Std.int(idleClip.offsX * scale + idleDrawnW / 2);
			var yOffset = Std.int(idleClip.offsY * scale + idleDrawnH / 2);
			var newX = Std.int(pos.x) + xOffset;
			var newY = Std.int(pos.y) + yOffset;
			if (sustain.x != newX || sustain.y != newY) {
				sustain.x = newX;
				sustain.y = newY;
			}
		}

		NoteskinEditor.sustainBuf.update();
		lastSustainArray = state.sustainSprites;
		lastSustainHandle = handle;
		if (handle != null) {
			lastSustainTexUnit = handle.texUnit;
			lastSustainTexSlot = handle.texSlot;
			if (handle.texture != null) {
				lastSustainTexW = handle.texture.width;
				lastSustainTexH = handle.texture.height;
				lastSustainTexSlotsX = handle.texture.slotsX;
			}
		}
		lastSustainPreview = state.showSustainPreview;
	}

	function updateReceptorState(newState:EditState) {
		state.currentState = newState;
		updateReceptorVisuals();
		state.ui.updateInstructionsText();
	}
}


@:publicFields
private class NoteskinEditorUI {
	var state:NoteskinEditor;

	static inline var BTN_GAP:Int = 3;
	static inline var PANEL_PAD:Int = 5;
	static inline var STATE_SCALE:Float = 0.8;
	static inline var BTN_SCALE:Float = 0.84;

	static inline var COL_STATE_BG:Int = 0x002244FF;
	static inline var COL_STATE_ACT:Int = 0x004488FF;
	static inline var COL_MODE_BG:Int = 0x332200FF;
	static inline var COL_MODE_ACT:Int = 0x664400FF;
	static inline var COL_ACTION_BG:Int = 0x003322FF;
	static inline var COL_ACTION_ACT:Int = 0x006644FF;
	static inline var COL_DANGER_BG:Int = 0x440000FF;
	static inline var COL_DANGER_ACT:Int = 0x880000FF;
	static inline var COL_INFO_BG:Int = 0x222233FF;

	static var MARKERS(get, null):Array<TextFormatMarkerPair>;

	static function get_MARKERS():Array<TextFormatMarkerPair> {
		if (MARKERS == null) {
			MARKERS = [
				new TextFormatMarkerPair('#M1#', Color.CYAN),
				new TextFormatMarkerPair('#M2#', 0xFFFF5353),
				new TextFormatMarkerPair('#M3#', 0xFF53FF53),
				new TextFormatMarkerPair('#M4#', 0xFF5353FF),
				new TextFormatMarkerPair('#M5#', Color.YELLOW),
				new TextFormatMarkerPair('#M6#', 0xFFFF9933),
				new TextFormatMarkerPair('#M7#', 0xFFFF33FF),
				new TextFormatMarkerPair('#M8#', 0xFF33FF33),
				new TextFormatMarkerPair('#M9#', 0xFFFF00FF),
				new TextFormatMarkerPair('#M10#', 0xFF00CED1),
				new TextFormatMarkerPair('#M11#', 0xFFFF6347),
				new TextFormatMarkerPair('#M12#', 0xFF0033A0)
			];
		}
		return MARKERS;
	}

	public function new(state:NoteskinEditor) {
		this.state = state;
	}


	static function getSpriteFrame(action:String):Int {
		return switch (action) {
			case "mode_clippos": 0;
			case "mode_clipsize": 1;
			case "mode_offset": 2;
			case "mode_clipid": 3;
			case "mode_global": 4;
			case "sustain_toggle": 5;
			case "sust_texrot_p90": 6;
			case "sust_texrot_m90": 7;
			case "sust_rot_p45": 8;
			case "sust_rot_m45": 9;
			case "gap_p1": 10;
			case "gap_m1": 11;
			case "gap_p10": 12;
			case "gap_m10": 13;
			case "mania_switch_p1": 14;
			case "mania_switch_m1": 15;
			case "spritesheet_toggle": 16;
			case "show_instructions": 17;
			case "mania_create": 18;
			case "switch_state_idle": 19;
			case "switch_state_color": 20;
			case "switch_state_press": 21;
			case "switch_state_confirm": 22;
			case "switch_state_holdbody": 23;
			case "switch_state_holdtail": 24;
			default: -1;
		};
	}


	static function getBgColor(action:String):Int {
		if (action.startsWith("mode_"))
			return COL_MODE_BG;
		if (action.startsWith("sust_"))
			return COL_MODE_BG;
		if (action == "mania_create" || action == "show_instructions")
			return COL_DANGER_BG;
		if (action == "sustain_toggle")
			return COL_ACTION_BG;

		return COL_ACTION_BG;
	}


	static function displayW(frameID:Int):Int {
		var f = NoteskinGUISprite.ATLAS_FRAMES[frameID];
		return Math.round(f.width * BTN_SCALE);
	}

	static function displayH(frameID:Int):Int {
		var f = NoteskinGUISprite.ATLAS_FRAMES[frameID];
		return Math.round(f.height * BTN_SCALE);
	}


	function makeSpriteButton(x:Int, y:Int, action:String, frameID:Int, bgCol:Int):{box:RepeatSprite, sprite:NoteskinGUISprite, action:String} {
		var dw = displayW(frameID);
		var dh = displayH(frameID);
		var box = new RepeatSprite(x, y, dw, dh);
		box.c = bgCol;
		box.c.aF = 0.7;
		NoteskinEditor.gridBuf.addElement(box);

		var sprite:NoteskinGUISprite = null;
		if (NoteskinEditor.guiSpriteBuf != null) {
			sprite = new NoteskinGUISprite();
			sprite.x = x;
			sprite.y = y;
			sprite.changeID(frameID);
			sprite.w = dw;
			sprite.h = dh;
			sprite.alpha = 0.85;
			NoteskinEditor.guiSpriteBuf.addElement(sprite);
			state.guiSprites.push(sprite);
		}

		return {box: box, sprite: sprite, action: action};
	}

	function makePlainButton(x:Int, y:Int, w:Int, h:Int, action:String, bgCol:Int):{box:RepeatSprite, sprite:NoteskinGUISprite, action:String} {
		var box = new RepeatSprite(x, y, w, h);
		box.c = bgCol;
		box.c.aF = 0.7;
		NoteskinEditor.gridBuf.addElement(box);
		return {box: box, sprite: null, action: action};
	}


	function buildGUIPanel() {
		var allActions:Array<String> = [
			"switch_state_idle",
			"switch_state_color",
			"switch_state_press",
			"switch_state_confirm",
			"switch_state_holdbody",
			"switch_state_holdtail",
			"sust_texrot_p90",
			"sust_texrot_m90",
			"sust_rot_p45",
			"sust_rot_m45",
			"gap_p1",
			"gap_m1",
			"gap_p10",
			"gap_m10",
			"mania_switch_p1",
			"mania_switch_m1",
			"mode_clippos",
			"mode_clipsize",
			"mode_offset",
			"mode_clipid",
			"mode_global",
			"sustain_toggle",
			"show_instructions",
			"mania_create",
		];

		var squareDefs:Array<{
			action:String,
			w:Int,
			h:Int,
			frameID:Int
		}> = [];
		var wideDefs:Array<{
			action:String,
			w:Int,
			h:Int,
			frameID:Int
		}> = [];

		for (action in allActions) {
			var frameID = getSpriteFrame(action);
			if (frameID < 0)
				continue;
			var f = NoteskinGUISprite.ATLAS_FRAMES[frameID];
			var entry = {
				action: action,
				w: displayW(frameID),
				h: displayH(frameID),
				frameID: frameID
			};
			if (f.width < 150) {
				squareDefs.push(entry);
			} else {
				wideDefs.push(entry);
			}
		}

		var pad = PANEL_PAD;

		var sqW = squareDefs.length > 0 ? squareDefs[0].w : 0;
		var sqH = squareDefs.length > 0 ? squareDefs[0].h : 0;
		var leftColW = (sqW > 0) ? (sqW * 2 + BTN_GAP) : 0;
		var leftRows = Std.int(Math.ceil(squareDefs.length / 2));
		var leftContentH = (leftRows > 0) ? (leftRows * (sqH + BTN_GAP) - BTN_GAP) : 0;
		var leftPanelW = leftColW + pad * 2;
		var leftPanelH = leftContentH + pad * 2;
		var leftPanelX = 4;
		var leftPanelY = 4;

		if (state.guiLeftBackground == null) {
			state.guiLeftBackground = new RepeatSprite(leftPanelX, leftPanelY, leftPanelW, leftPanelH);
			state.guiLeftBackground.c = 0x000000FF;
			state.guiLeftBackground.c.aF = 0.7;
			NoteskinEditor.gridBuf.addElement(state.guiLeftBackground);
		} else {
			state.guiLeftBackground.x = leftPanelX;
			state.guiLeftBackground.y = leftPanelY;
			state.guiLeftBackground.w = leftPanelW;
			state.guiLeftBackground.h = leftPanelH;
			NoteskinEditor.gridBuf.updateElement(state.guiLeftBackground);
		}

		var lx = 0;
		var ly = 0;
		for (i in 0...squareDefs.length) {
			var d = squareDefs[i];
			var bx = leftPanelX + pad + lx;
			var by = leftPanelY + pad + ly;
			var bgCol = getBgColor(d.action);
			state.guiButtons.push(makeSpriteButton(bx, by, d.action, d.frameID, bgCol));
			lx += d.w + BTN_GAP;
			if ((i + 1) % 2 == 0) {
				lx = 0;
				ly += d.h + BTN_GAP;
			}
		}

		var wdW = wideDefs.length > 0 ? wideDefs[0].w : 0;
		var wdH = wideDefs.length > 0 ? wideDefs[0].h : 0;
		var rightColW = (wdW > 0) ? wdW : 0;
		var rightRows = wideDefs.length;
		var rightContentH = (rightRows > 0) ? (rightRows * (wdH + BTN_GAP) - BTN_GAP) : 0;
		var rightPanelW = rightColW + pad * 2;
		var rightPanelH = rightContentH + pad * 2;
		var rightPanelX = Main.INITIAL_WIDTH - rightPanelW - 4;
		var rightPanelY = 4;

		if (state.guiBackground == null) {
			state.guiBackground = new RepeatSprite(rightPanelX, rightPanelY, rightPanelW, rightPanelH);
			state.guiBackground.c = 0x000000FF;
			state.guiBackground.c.aF = 0.7;
			NoteskinEditor.gridBuf.addElement(state.guiBackground);
		} else {
			state.guiBackground.x = rightPanelX;
			state.guiBackground.y = rightPanelY;
			state.guiBackground.w = rightPanelW;
			state.guiBackground.h = rightPanelH;
			NoteskinEditor.gridBuf.updateElement(state.guiBackground);
		}

		var ry = 0;
		for (i in 0...wideDefs.length) {
			var d = wideDefs[i];
			var bx = rightPanelX + pad;
			var by = rightPanelY + pad + ry;
			var bgCol = getBgColor(d.action);
			state.guiButtons.push(makeSpriteButton(bx, by, d.action, d.frameID, bgCol));
			ry += d.h + BTN_GAP;
		}

		if (NoteskinEditor.guiSpriteBuf != null) {
			NoteskinEditor.guiSpriteBuf.update();
		}

		var readoutX = rightPanelX - pad - 180;
		if (readoutX < leftPanelX + leftPanelW + 8)
			readoutX = leftPanelX + leftPanelW + 8;
		var readoutY = rightPanelY;
		NoteskinEditor.guiStateText.x = readoutX;
		NoteskinEditor.guiStateText.y = readoutY;
		NoteskinEditor.guiStateText.addProgram();

		updateStateReadout();
		NoteskinEditor.guiStateText.refresh();
	}


	function buildStateReadoutText():String {
		if (state.createManiaPopupActive)
			return "";
		if (state.confirmationPopupType != NONE)
			return "";
		if (state.showInstructionsPopup)
			return "";

		var stateName = state.clipEditor.getStateName(state.currentState);
		var stateColor = switch (state.currentState) {
			case IDLE: "#M1#";
			case COLOR: "#M2#";
			case PRESS: "#M3#";
			case CONFIRM: "#M4#";
			case HOLD_BODY: "#M10#";
			case HOLD_TAIL: "#M11#";
			default: "";
		};

		var clipIndex = state.clipEditor.getClipIndexForReceptor(state.selectedIndex);
		var clip = state.clipEditor.getClipForIndex(clipIndex);
		var basicClip:BasicNoteskinClip = state.clipEditor.getBasicClipForState(clip, state.currentState);
		var basicHoldClip:BasicNoteskinClip = state.clipEditor.getClipForIndex(clipIndex).holdBody;

		var editModeName = state.clipEditor.getEditModeName(state.editMode);
		var editModeColor = state.clipEditor.getEditModeColor(state.editMode);

		var result = '';
		if (state.spriteSheetMode) {
			result += '#M9#[SPRITESHEET MODE]#M9#\n';
		}
		result += 'Mania: #M5#[${state.currentManiaIndex + 1}/${state.availableManiaConfigs.length + 1} - ${state.maxReceptors}K]#M5#\n';
		result += 'Gap: #M5#[${state.currentConfig.gap}px]#M5#\n';

		if (state.editMode == GLOBAL_TRANSFORM) {
			var modeName = state.globalScaleMode ? "Scale" : "Offset";
			var modeColor = state.globalScaleMode ? "#M4#" : "#M6#";
			result += 'Global Transform Mode: ${modeColor}$modeName${modeColor}\n';
			if (state.globalScaleMode) {
				result += '#M5#Scale: ${Math.round(state.currentConfig.scale * 100) / 100}#M5#\nPress LEFT/RIGHT to adjust\n\n';
			} else {
				result += '#M5#Off X:${state.currentConfig.offsetX} Y:${state.currentConfig.offsetY}#M5#\nPress Arrow Keys to adjust\n\n';
			}
		}

		result += 'State: ${stateColor}${stateName}${stateColor}\n';
		result += 'Receptor: #M5#[${state.selectedIndex + 1}/${state.maxReceptors}]#M5#\n';

		if (state.editMode != GLOBAL_TRANSFORM) {
			result += 'Mode: ${editModeColor}${editModeName}${editModeColor}\n';
			result += 'Texcoord info:\n\n#M7#Pos: ${basicClip.clipX},${basicClip.clipY} Size: ${basicClip.clipW}x${basicClip.clipH}#M7#\n';
			result += '#M6#Off: ${basicClip.offsX},${basicClip.offsY}#M6#\n';
		}

		if (!state.spriteSheetMode) {
			result += 'Sust. texcoord rotation: #M10#${basicHoldClip.rotation}D#M10#';
		}

		if (state.currentManiaIndex == state.availableManiaConfigs.length) {
			result += '\n#M2#[CLIP PREVIEW ON]#M2#';
		}
		if (state.showSustainPreview) {
			result += '\n#M10#[SUSTAIN PREVIEW ON]#M10#';
		}

		return result;
	}

	function updateStateReadout() {
		if (NoteskinEditor.guiStateText == null)
			return;
		var pad = PANEL_PAD;
		NoteskinEditor.guiStateText.refresh();
		var readoutX = state.guiBackground.x - pad - NoteskinEditor.guiStateText.width;
		if (state.guiLeftBackground != null) {
			var minX = state.guiLeftBackground.x + state.guiLeftBackground.w + 8;
			if (readoutX < minX)
				readoutX = minX;
		}
		NoteskinEditor.guiStateText.x = readoutX;
		NoteskinEditor.guiStateText.y = state.guiBackground.y;
		var newText = buildStateReadoutText();
		if (NoteskinEditor.guiStateText.text != newText) {
			NoteskinEditor.guiStateText.text = newText;
		}

		NoteskinEditor.guiStateText.x = Main.INITIAL_WIDTH - NoteskinEditor.guiStateText.width - 4;
	}


	function updateButtonHighlights() {
		for (btn in state.guiButtons) {
			var isActive = false;

			switch (btn.action) {
				case "mode_clippos":
					isActive = (state.editMode == CLIP_POS);
				case "mode_clipsize":
					isActive = (state.editMode == CLIP_SIZE);
				case "mode_offset":
					isActive = (state.editMode == OFFSET);
				case "mode_clipid":
					isActive = (state.editMode == CLIP_ID);
				case "mode_global":
					isActive = (state.editMode == GLOBAL_TRANSFORM);
				case "sustain_toggle":
					isActive = state.showSustainPreview;

				case "show_instructions":
					isActive = state.showInstructionsPopup;
				default:
			}

			if (isActive) {
				btn.box.c.aF = 1.0;
			} else {
				btn.box.c.aF = 0.7;
			}
			NoteskinEditor.gridBuf.updateElement(btn.box);

			if (btn.sprite != null) {
				btn.sprite.alpha = isActive ? 1.0 : 0.85;
				if (NoteskinEditor.guiSpriteBuf != null) {
					NoteskinEditor.guiSpriteBuf.updateElement(btn.sprite);
				}
			}
		}
	}


	function buildInstructionsPopupText():String {
		return "#M1#KEYBOARD / MOUSE INSTRUCTIONS#M1#\n\n"
			+ "#M5#--- Edit State (1-6) ---#M5#\n"
			+ "1=Idle  2=Color  3=Press\n4=Confirm  5=Sust.Note  6=Sust.Tail\n\n"
			+ "#M2#--- Edit Mode (ALT+1-5) ---#M2#\n"
			+ "1=Clip X/Y  2=Clip W/H\n3=Offset  4=Clip Index\n5=Global Transform\n\n"
			+ "#M3#--- Navigation ---#M3#\n"
			+ "Switch Mania: SHIFT+UP/DOWN\n"
			+ "Switch Receptor: Click note\n"
			+ "  or SHIFT+LEFT/RIGHT\n\n"
			+ "#M4#--- Editing ---#M4#\n"
			+ "Edit values: Arrow Keys\n"
			+ "Adjust Gap: ALT+LEFT/RIGHT/Wheel\n"
			+ "Move properties: Drag Mouse\n"
			+ "#M9#(CTRL+ for 10x on all)#M9#\n\n"
			+ "#M10#--- Sustain ---#M10#\n"
			+ "Toggle preview: CTRL+R\n"
			+ "Cycle rotation: hold R + LEFT/RIGHT\n"
			+ "Click sustain top to rotate (debug)\n\n"
			+ "#M5#--- Other ---#M5#\n"
			+ "Create Mania: SHIFT+M\n"
			+ "Toggle Axis: SPACE\n"
			+ "Toggle Spritesheet: Hold click\n"
			+ "Close editor: ESC\n\n"
			+ "#M1#[ESC] Close this popup#M1#";
	}

	function ensureInstructionsText() {
		NoteskinEditor.instructionsText.addProgram();
	}

	function renderInstructionsPopup() {
		if (!state.showInstructionsPopup)
			return;
		ensureInstructionsText();

		if (state.popupBackground == null) {
			state.popupBackground = new RepeatSprite(0, 0, 0, 0);
			state.popupBackground.c = 0x000000FF;
			state.popupBackground.c.aF = 0.75;
			NoteskinEditor.gridBuf.addElement(state.popupBackground);
		}

		NoteskinEditor.instructionsText.text = buildInstructionsPopupText();
		NoteskinEditor.instructionsText.alignment = LEFT;
		NoteskinEditor.instructionsText.scale = 0.7;
		NoteskinEditor.instructionsText.alpha = 1;
		NoteskinEditor.instructionsText.refresh();

		var padding = 12;
		var totalW = Std.int(NoteskinEditor.instructionsText.width + padding * 2);
		var totalH = Std.int(NoteskinEditor.instructionsText.height + padding * 2);
		var bgX = Std.int((Main.INITIAL_WIDTH - totalW) / 2);
		var bgY = Std.int((Main.INITIAL_HEIGHT - totalH) / 2);

		NoteskinEditor.instructionsText.x = bgX + padding;
		NoteskinEditor.instructionsText.y = bgY + padding;
		state.popupBackground.x = bgX;
		state.popupBackground.y = bgY;
		state.popupBackground.w = totalW;
		state.popupBackground.h = totalH;

		NoteskinEditor.gridBuf.updateElement(state.popupBackground);
		NoteskinEditor.gridBuf.update();
	}

	function hideInstructionsPopup() {
		state.showInstructionsPopup = false;
		if (state.popupBackground != null) {
			NoteskinEditor.gridBuf.removeElement(state.popupBackground);
			state.popupBackground = null;
		}
		if (NoteskinEditor.instructionsText != null) {
			NoteskinEditor.instructionsText.alpha = 0;
		}
		state.ui.updateButtonHighlights();
	}


	function initInstructionsText() {
		buildGUIPanel();
		updateButtonHighlights();
		updateStateReadout();
	}

	function updateInstructionsText() {
		if (!state.showEditor)
			return;

		if (state.showInstructionsPopup) {
			renderInstructionsPopup();
			return;
		}

		if (state.createManiaPopupActive) {
			renderCreateManiaPopup();
			return;
		}

		if (state.confirmationPopupType != NONE) {
			renderConfirmationPopup();
			return;
		}

		updateStateReadout();
		updateButtonHighlights();
	}

	function positionInstructionsTextBottomRight() {
	}

	function renderCreateManiaPopup() {
		if (!state.createManiaPopupActive)
			return;
		ensureInstructionsText();

		if (state.popupBackground == null) {
			state.popupBackground = new RepeatSprite(0, 0, 0, 0);
			state.popupBackground.c = 0x000000FF;
			state.popupBackground.c.aF = 0.6;
			NoteskinEditor.gridBuf.addElement(state.popupBackground);
		}

		var popupText = "#M6#=== CREATE NEW MANIA ===#M6#\n"
			+ "How many keys this time?\n"
			+ '(Enter a number 1-64) #M5#${state.createManiaInput != "" ? state.createManiaInput : "_"} Keys#M5#\n';

		if (state.createManiaError != "") {
			popupText += '#M2#${state.createManiaError}#M2#\n';
		}

		popupText += "\n#M1#[ENTER] Confirm#M1#   #M3#[ESC] Cancel#M3#";

		NoteskinEditor.instructionsText.text = popupText;
		NoteskinEditor.instructionsText.alignment = CENTER;
		NoteskinEditor.instructionsText.scale = 1.2;
		NoteskinEditor.instructionsText.alpha = 1;

		NoteskinEditor.instructionsText.refresh();

		NoteskinEditor.instructionsText.x = (Main.INITIAL_WIDTH - NoteskinEditor.instructionsText.width) / 2;
		NoteskinEditor.instructionsText.y = (Main.INITIAL_HEIGHT - NoteskinEditor.instructionsText.height) / 2;

		var padding = 20;
		state.popupBackground.x = Std.int(NoteskinEditor.instructionsText.x - padding);
		state.popupBackground.y = Std.int(NoteskinEditor.instructionsText.y - padding);
		state.popupBackground.w = Std.int(NoteskinEditor.instructionsText.width + padding * 2);
		state.popupBackground.h = Std.int(NoteskinEditor.instructionsText.height + padding * 2);
		NoteskinEditor.gridBuf.updateElement(state.popupBackground);
		NoteskinEditor.gridBuf.update();
	}

	function renderConfirmationPopup() {
		if (state.confirmationPopupType == NONE)
			return;
		ensureInstructionsText();

		if (state.popupBackground == null) {
			state.popupBackground = new RepeatSprite(0, 0, 0, 0);
			state.popupBackground.c = 0x000000FF;
			state.popupBackground.c.aF = 0.6;
			NoteskinEditor.gridBuf.addElement(state.popupBackground);
		}

		var titleColor = switch (state.confirmationPopupType) {
			case SAVE: "#M2#";
			case IMPORT_VANILLA: "#M3#";
			case IMPORT_LETTERED: "#M1#";
			case SWITCH_NOTESKIN: "#M12#";
			case EXIT: "#M6#";
			default: "#M1#";
		};
		var title = switch (state.confirmationPopupType) {
			case SAVE: "SAVE NOTESKIN";
			case IMPORT_VANILLA: "IMPORT VANILLA ATLAS";
			case IMPORT_LETTERED: "IMPORT LETTERED ATLAS";
			case SWITCH_NOTESKIN: "SWITCH NOTESKIN";
			case EXIT: 'EXIT NOTESKIN EDITOR';
			default: "CONFIRM";
		};
		var body = switch (state.confirmationPopupType) {
			case SAVE: "with the current one.";
			case IMPORT_VANILLA: "with one from a vanilla atlas.";
			case IMPORT_LETTERED: "with one from a lettered atlas.";
			case SWITCH_NOTESKIN: "loading the next noteskin.";
			case EXIT: "exiting in this session.";
			default: "";
		};

		var popupText = titleColor
			+ "=== "
			+ title
			+ " ==="
			+ titleColor
			+ '\nAre you sure? You'
			+
			(state.confirmationPopupType == EXIT ? 'r current noteskin\ndata will be saved for later when' : (state.confirmationPopupType == SWITCH_NOTESKIN ? 'will\nlose your noteskin data when' : 'will\noverwrite your old noteskin data'))
			+ '\n$body'
			+ "\n#M1#[ENTER] Confirm#M1#   #M3#[ESC] Cancel#M3#";

		NoteskinEditor.instructionsText.text = popupText;
		NoteskinEditor.instructionsText.alignment = CENTER;
		NoteskinEditor.instructionsText.scale = 1.2;
		NoteskinEditor.instructionsText.alpha = 1;

		NoteskinEditor.instructionsText.refresh();

		NoteskinEditor.instructionsText.x = (Main.INITIAL_WIDTH - NoteskinEditor.instructionsText.width) / 2;
		NoteskinEditor.instructionsText.y = (Main.INITIAL_HEIGHT - NoteskinEditor.instructionsText.height) / 2;

		var padding = 20;
		state.popupBackground.x = Std.int(NoteskinEditor.instructionsText.x - padding);
		state.popupBackground.y = Std.int(NoteskinEditor.instructionsText.y - padding);
		state.popupBackground.w = Std.int(NoteskinEditor.instructionsText.width + padding * 2);
		state.popupBackground.h = Std.int(NoteskinEditor.instructionsText.height + padding * 2);
		NoteskinEditor.gridBuf.updateElement(state.popupBackground);
		NoteskinEditor.gridBuf.update();
	}
}


@:publicFields
private class NoteskinEditorInputHandler {
	var state:NoteskinEditor;

	public function new(state:NoteskinEditor) {
		this.state = state;
	}

	static function hitTestBox(box:RepeatSprite, mx:Float, my:Float):Bool {
		return mx >= box.x && mx <= box.x + box.w && my >= box.y && my <= box.y + box.h;
	}

	function addEvents() {
		#if !android
		var window = Application.current.window;
		window.onKeyDown.add(handleKeyDown);
		window.onKeyUp.add(handleKeyUp);
		window.onMouseDown.add(handleMouseDown);
		window.onMouseUp.add(handleMouseUp);
		window.onMouseMove.add(handleMouseMove);
		window.onMouseWheel.add(handleMouseWheel);
		#end
	}

	function removeEvents() {
		#if !android
		var window = Application.current.window;
		window.onKeyDown.remove(handleKeyDown);
		window.onKeyUp.remove(handleKeyUp);
		window.onMouseDown.remove(handleMouseDown);
		window.onMouseUp.remove(handleMouseUp);
		window.onMouseMove.remove(handleMouseMove);
		window.onMouseWheel.remove(handleMouseWheel);
		#end
	}

	function setCursor(cursor:MouseCursor) {
		var window = Application.current.window;
		if (window != null) {
			window.cursor = cursor;
		}
	}


	public function handleKeyDown(key:KeyCode, modifier:KeyModifier) {
		state.isCtrlPressed = (modifier & KeyModifier.CTRL) != 0;
		state.isShiftPressed = (modifier & KeyModifier.SHIFT) != 0;
		state.isAltPressed = (modifier & KeyModifier.ALT) != 0;
		if (key == KeyCode.R)
			state.isRPressed = true;

		if (state.createManiaPopupActive) {
			handleCreateManiaPopupInput(key);
			return;
		}

		if (state.confirmationPopupType != NONE) {
			handleConfirmationPopupInput(key);
			return;
		}

		if (key == KeyCode.ESCAPE) {
			if (state.showInstructionsPopup) {
				Main.current.playScrollSound();
				state.ui.hideInstructionsPopup();
				return;
			}
			if (state.spriteSheetMode) {
				Main.current.playScrollSound();
				state.clipEditor.toggleSpritesheetMode();
			} else {
				Main.current.playCancelSound();
				state.toggleEditor();
			}
			return;
		}

		if (key == KeyCode.BACKSPACE) {
			if (state.confirmationPopupType == EXIT)
				state.maniaManager.cancelConfirmationPopup();
			else
				state.maniaManager.openConfirmationPopup(EXIT);
			return;
		}

		if (!state.showEditor)
			return;

		if (state.showInstructionsPopup)
			return;

		if (state.isCtrlPressed) {
			switch (key) {
				case KeyCode.R:
					state.showSustainPreview = !state.showSustainPreview;
					Main.current.playScrollSound();
					state.renderer.updateSustainVisuals();
					Main.current.playScrollSound();
					state.ui.updateInstructionsText();
					return;
				default:
			}
		}

		if (key == KeyCode.SPACE) {
			if (state.editMode == GLOBAL_TRANSFORM) {
				state.globalScaleMode = !state.globalScaleMode;
				var modeName = state.globalScaleMode ? "Scale" : "Offset";
				Main.current.playScrollSound();
				state.ui.updateInstructionsText();
			}
			return;
		}

		if (!state.spriteSheetMode && !state.isAltPressed) {
			var newStateIdx:Int = switch (key) {
				case KeyCode.NUMBER_1 | KeyCode.NUMPAD_1: 0;
				case KeyCode.NUMBER_2 | KeyCode.NUMPAD_2: 1;
				case KeyCode.NUMBER_3 | KeyCode.NUMPAD_3: 2;
				case KeyCode.NUMBER_4 | KeyCode.NUMPAD_4: 3;
				case KeyCode.NUMBER_5 | KeyCode.NUMPAD_5: 4;
				case KeyCode.NUMBER_6 | KeyCode.NUMPAD_6: 5;
				default: -1;
			};
			if (newStateIdx != -1) {
				state.renderer.updateReceptorState(newStateIdx);
				return;
			}
		}

		if (!state.spriteSheetMode && state.isAltPressed) {
			var newModeIdx:Int = switch (key) {
				case KeyCode.NUMBER_1 | KeyCode.NUMPAD_1: 0;
				case KeyCode.NUMBER_2 | KeyCode.NUMPAD_2: 1;
				case KeyCode.NUMBER_3 | KeyCode.NUMPAD_3: 2;
				case KeyCode.NUMBER_4 | KeyCode.NUMPAD_4: 3;
				case KeyCode.NUMBER_5 | KeyCode.NUMPAD_5: 4;
				default: -1;
			};
			if (newModeIdx != -1) {
				state.clipEditor.setEditMode(newModeIdx);
				return;
			}
		}

		switch (key) {
			case KeyCode.M:
				if (state.isShiftPressed) {
					state.maniaManager.createNewMania();
				}
			case KeyCode.SPACE:
				if (!state.spriteSheetMode && state.editMode != GLOBAL_TRANSFORM) {
					Main.current.playCancelSound();
					state.clipEditor.toggleAxisProperty();
				}
			case KeyCode.UP:
				if (state.isShiftPressed) {
					Main.current.playScrollSound();
					state.maniaManager.switchMania(1);
					state.clipEditor.checkInvalidClipIDPlace();
				} else if (state.spriteSheetMode) {
					Main.current.playScrollSound();
					state.clipEditor.selectPreviousIndex();
				} else if (state.isCtrlPressed && state.editMode != CLIP_ID && state.editMode != GLOBAL_TRANSFORM) {
					state.clipEditor.adjustAxisValue(-10, "Y");
				} else if (state.editMode == GLOBAL_TRANSFORM) {
					if (state.globalScaleMode) {
						state.currentConfig.scale += 0.05;
						state.renderer.updateGlobalTransform();
					} else {
						state.currentConfig.offsetY -= state.isCtrlPressed ? 10 : 1;
						state.renderer.updateGlobalTransform();
					}
				} else {
					state.clipEditor.adjustAxisValue(-1, "Y");
				}
			case KeyCode.DOWN:
				if (state.isShiftPressed) {
					Main.current.playScrollSound();
					state.maniaManager.switchMania(-1);
					state.clipEditor.checkInvalidClipIDPlace();
				} else if (state.spriteSheetMode) {
					Main.current.playScrollSound();
					state.clipEditor.selectNextIndex();
				} else if (state.isCtrlPressed && state.editMode != CLIP_ID && state.editMode != GLOBAL_TRANSFORM) {
					state.clipEditor.adjustAxisValue(10, "Y");
				} else if (state.editMode == GLOBAL_TRANSFORM) {
					if (state.globalScaleMode) {
						state.currentConfig.scale -= 0.05;
						if (state.currentConfig.scale < 0.1)
							state.currentConfig.scale = 0.1;
						state.renderer.updateGlobalTransform();
					} else {
						state.currentConfig.offsetY += state.isCtrlPressed ? 10 : 1;
						state.renderer.updateGlobalTransform();
					}
				} else {
					state.clipEditor.adjustAxisValue(1, "Y");
				}
			case KeyCode.LEFT:
				if (state.showSustainPreview && state.isRPressed && !(state.isAltPressed || state.isShiftPressed || state.isCtrlPressed)) {
					Main.current.playScrollSound();
					state.clipEditor.rotateCurrentClip(-1);
				} else if (state.spriteSheetMode) {
					state.clipEditor.selectPreviousIndex();
				} else if (state.isAltPressed) {
					state.maniaManager.adjustGap(state.isCtrlPressed ? -10 : -1);
				} else if (state.isShiftPressed) {
					state.clipEditor.selectPreviousIndex();
				} else if (state.isCtrlPressed && state.editMode != CLIP_ID && state.editMode != GLOBAL_TRANSFORM) {
					state.clipEditor.adjustAxisValue(-10, "X");
				} else if (state.editMode == GLOBAL_TRANSFORM) {
					if (state.globalScaleMode) {
						state.currentConfig.scale -= 0.05;
						if (state.currentConfig.scale < 0.1)
							state.currentConfig.scale = 0.1;
						state.renderer.updateGlobalTransform();
					} else {
						state.currentConfig.offsetX -= state.isCtrlPressed ? 10 : 1;
						state.renderer.updateGlobalTransform();
					}
				} else {
					state.clipEditor.adjustAxisValue(-1, "X");
				}
			case KeyCode.RIGHT:
				if (state.showSustainPreview && state.isRPressed && !(state.isAltPressed || state.isShiftPressed || state.isCtrlPressed)) {
					Main.current.playScrollSound();
					state.clipEditor.rotateCurrentClip(1);
				} else if (state.spriteSheetMode) {
					state.clipEditor.selectNextIndex();
				} else if (state.isAltPressed) {
					state.maniaManager.adjustGap(state.isCtrlPressed ? 10 : 1);
				} else if (state.isShiftPressed) {
					state.clipEditor.selectNextIndex();
				} else if (state.isCtrlPressed && state.editMode != CLIP_ID && state.editMode != GLOBAL_TRANSFORM) {
					state.clipEditor.adjustAxisValue(10, "X");
				} else if (state.editMode == GLOBAL_TRANSFORM) {
					if (state.globalScaleMode) {
						state.currentConfig.scale += 0.05;
						state.renderer.updateGlobalTransform();
					} else {
						state.currentConfig.offsetX += state.isCtrlPressed ? 10 : 1;
						state.renderer.updateGlobalTransform();
					}
				} else {
					state.clipEditor.adjustAxisValue(1, "X");
				}
			default:
		}
	}

	public function handleKeyUp(key:KeyCode, modifier:KeyModifier) {
		state.isCtrlPressed = (modifier & KeyModifier.CTRL) != 0;
		state.isShiftPressed = (modifier & KeyModifier.SHIFT) != 0;
		state.isAltPressed = (modifier & KeyModifier.ALT) != 0;
		if (key == KeyCode.R)
			state.isRPressed = false;
	}

	function handleCreateManiaPopupInput(key:KeyCode) {
		switch (key) {
			case KeyCode.ESCAPE:
				state.maniaManager.cancelCreateMania();
				state.ui.updateInstructionsText();
				return;
			case KeyCode.RETURN:
				state.maniaManager.confirmCreateMania();
				state.ui.updateInstructionsText();
				return;
			case KeyCode.BACKSPACE:
				if (state.createManiaInput.length > 0) {
					state.createManiaInput = state.createManiaInput.substring(0, state.createManiaInput.length - 1);
					state.createManiaError = "";
				}
			default:
		}

		var num = key - 0x30;
		var num2 = key - 0x40000059;
		if (((num >= 0 && num < 10) || (num2 >= 0 && num2 < 10)) && state.createManiaInput.length < 2) {
			var digit = num >= 0 && num < 10 ? num : num2;
			state.createManiaInput += Std.string(digit);
			state.createManiaError = "";
		}
	}

	function handleConfirmationPopupInput(key:KeyCode) {
		switch (key) {
			case KeyCode.ESCAPE:
				state.maniaManager.cancelConfirmationPopup();
				state.ui.updateInstructionsText();
				return;
			case KeyCode.RETURN:
				state.maniaManager.confirmConfirmationPopup();
				state.ui.updateInstructionsText();
				return;
			default:
		}
	}


	function handleGUIAction(action:String) {
		switch (action) {
			case "mode_clippos":
				state.clipEditor.setEditMode(0);
			case "mode_clipsize":
				state.clipEditor.setEditMode(1);
			case "mode_offset":
				state.clipEditor.setEditMode(2);
			case "mode_clipid":
				state.clipEditor.setEditMode(3);
			case "mode_global":
				state.clipEditor.setEditMode(4);
			case "sustain_toggle":
				Main.current.playScrollSound();
				state.showSustainPreview = !state.showSustainPreview;
				state.renderer.updateSustainVisuals();
			case "sust_texrot_m90":
				state.clipEditor.rotateCurrentClip(1);
			case "sust_texrot_p90":
				state.clipEditor.rotateCurrentClip(-1);
			case "sust_rot_m45":
				state.clipEditor.rotateSustainSprite(state.selectedIndex, 45);
			case "sust_rot_p45":
				state.clipEditor.rotateSustainSprite(state.selectedIndex, -45);
			case "gap_m10":
				state.maniaManager.adjustGap(-10);
			case "gap_m1":
				state.maniaManager.adjustGap(-1);
			case "gap_p1":
				state.maniaManager.adjustGap(1);
			case "gap_p10":
				state.maniaManager.adjustGap(10);
			case "mania_switch_p1":
				Main.current.playScrollSound();
				state.maniaManager.switchMania(1);
				state.clipEditor.checkInvalidClipIDPlace();
			case "mania_switch_m1":
				Main.current.playScrollSound();
				state.maniaManager.switchMania(-1);
				state.clipEditor.checkInvalidClipIDPlace();
			case "mania_create":
				if (state.createManiaPopupActive)
					state.maniaManager.cancelCreateMania();
				else
					state.maniaManager.createNewMania();
			case "show_instructions":
				Main.current.playScrollSound();
				state.showInstructionsPopup = true;
				state.ui.updateInstructionsText();
			case "switch_state_idle":
				state.clipEditor.toggleStateEqual(IDLE);
				state.clipEditor.checkInvalidClipIDPlace();
			case "switch_state_color":
				state.clipEditor.toggleStateEqual(COLOR);
				state.clipEditor.checkInvalidClipIDPlace();
			case "switch_state_press":
				state.clipEditor.toggleStateEqual(PRESS);
				state.clipEditor.checkInvalidClipIDPlace();
			case "switch_state_confirm":
				state.clipEditor.toggleStateEqual(CONFIRM);
				state.clipEditor.checkInvalidClipIDPlace();
			case "switch_state_holdbody":
				state.clipEditor.toggleStateEqual(HOLD_BODY);
				state.clipEditor.checkInvalidClipIDPlace();
			case "switch_state_holdtail":
				state.clipEditor.toggleStateEqual(HOLD_TAIL);
				state.clipEditor.checkInvalidClipIDPlace();
			default:
		}
		state.ui.updateInstructionsText();
	}

	function handleMouseDown(mouseX:Float, mouseY:Float, button:MouseButton) {
		if (!state.showEditor || button != MouseButton.LEFT)
			return;
		if (Application.current.window == null)
			return;

		if (state.createManiaPopupActive) {
			if (state.popupBackground != null) {
				if (hitTestBox(state.popupBackground, mouseX, mouseY)) {
					state.maniaManager.confirmCreateMania();
				} else {
					state.maniaManager.cancelCreateMania();
				}
			} else {
				state.maniaManager.cancelCreateMania();
			}
			state.ui.updateInstructionsText();
			return;
		}

		if (state.confirmationPopupType != NONE) {
			if (state.popupBackground != null) {
				if (hitTestBox(state.popupBackground, mouseX, mouseY)) {
					state.maniaManager.confirmConfirmationPopup();
				} else {
					state.maniaManager.cancelConfirmationPopup();
				}
			} else {
				state.maniaManager.cancelConfirmationPopup();
			}
			state.ui.updateInstructionsText();
			return;
		}

		if (state.showInstructionsPopup) {
			state.ui.hideInstructionsPopup();
			return;
		}

		for (btn in state.guiButtons) {
			if (btn.box == null)
				continue;
			if (hitTestBox(btn.box, mouseX, mouseY)) {
				handleGUIAction(btn.action);
				return;
			}
		}

		if (state.saveButtonBox != null && hitTestBox(state.saveButtonBox, mouseX, mouseY)) {
			if (state.confirmationPopupType == SAVE)
				state.maniaManager.cancelConfirmationPopup();
			else
				state.maniaManager.openConfirmationPopup(SAVE);
			return;
		}

		if (state.importButtonBox != null && hitTestBox(state.importButtonBox, mouseX, mouseY)) {
			if (state.confirmationPopupType == IMPORT_VANILLA)
				state.maniaManager.cancelConfirmationPopup();
			else
				state.maniaManager.openConfirmationPopup(IMPORT_VANILLA);
			return;
		}

		if (state.importButton18KBox != null && hitTestBox(state.importButton18KBox, mouseX, mouseY)) {
			if (state.confirmationPopupType == IMPORT_LETTERED)
				state.maniaManager.cancelConfirmationPopup();
			else
				state.maniaManager.openConfirmationPopup(IMPORT_LETTERED);
			return;
		}

		if (state.switchNoteskinButtonBox != null && hitTestBox(state.switchNoteskinButtonBox, mouseX, mouseY)) {
			if (state.confirmationPopupType == SWITCH_NOTESKIN)
				state.maniaManager.cancelConfirmationPopup();
			else
				state.maniaManager.openConfirmationPopup(SWITCH_NOTESKIN);
			return;
		}

		if (state.renderer.isPreviewMania() && !state.spriteSheetMode) {
			var hitIndex = state.clipEditor.findReceptorAt(mouseX, mouseY);
			if (hitIndex == -1) {
				var scrollZoneWidth:Float = 100.0;
				var leftScrollLeft = 0.0;
				var leftScrollRight = 0.0;
				if (state.guiLeftBackground != null) {
					leftScrollLeft = state.guiLeftBackground.x + state.guiLeftBackground.w;
					leftScrollRight = leftScrollLeft + scrollZoneWidth;
				}
				var rightScrollRight = 0.0;
				var rightScrollLeft = 0.0;
				if (state.guiBackground != null) {
					rightScrollRight = state.guiBackground.x;
					rightScrollLeft = rightScrollRight - scrollZoneWidth;
				}
				var inLeftZone = (leftScrollRight > 0) && (mouseX >= leftScrollLeft && mouseX < leftScrollRight);
				var inRightZone = (rightScrollLeft > 0) && (mouseX >= rightScrollLeft && mouseX < rightScrollRight);
				if (inLeftZone || inRightZone) {
					state.isPreviewScrolling = true;
					state.previewScrollStartY = mouseY;
					state.previewScrollStartOffset = state.previewScrollOffset;
					return;
				}
			}
		}

		if (state.showSustainPreview && !state.spriteSheetMode) {
			var sustainLength = 100;
			var hitMargin = 15;
			for (si in 0...state.sustainSprites.length) {
				var s = state.sustainSprites[si];
				if (s == null)
					continue;
				var sScale = s.scale != 0 ? s.scale : 1;
				var topY = s.y - sustainLength * sScale;
				if (mouseX >= s.x - hitMargin && mouseX <= s.x + hitMargin && mouseY >= topY - hitMargin && mouseY <= topY + hitMargin) {
					if (si != state.selectedIndex) {
						state.selectedIndex = si;
						state.renderer.updateReceptorVisuals();
					}
					state.clipEditor.rotateCurrentClip(1);
					return;
				}
			}
		}

		var hitAnyReceptor = false;
		if (!state.spriteSheetMode) {
			var hitIndex = state.clipEditor.findReceptorAt(mouseX, mouseY);
			if (hitIndex != -1) {
				hitAnyReceptor = true;
				if (hitIndex != state.selectedIndex) {
					state.selectedIndex = hitIndex;
					state.renderer.updateReceptorVisuals();
					state.ui.updateInstructionsText();
				}
			}
		}

		if (state.editMode == GLOBAL_TRANSFORM && !hitAnyReceptor) {
			state.globalScaleMode = !state.globalScaleMode;
			var modeName = state.globalScaleMode ? "Scale" : "Offset";
			state.ui.updateInstructionsText();
			Main.current.playScrollSound();
			return;
		}

		var note = state.clipEditor.getSelectedNote();
		if (note == null)
			return;

		var scale = state.currentConfig.scale;
		var clip = state.clipEditor.getSelectedClip();
		var sx = note.x + clip.offsX * scale;
		var sy = note.y + clip.offsY * scale;
		var sw = note.clipWidth * scale;
		var sh = note.clipHeight * scale;

		var inSprite = mouseX >= sx && mouseX <= sx + sw && mouseY >= sy && mouseY <= sy + sh;

		if (inSprite) {
			state.isHoldingMouse = true;
			state.isLongPress = false;
			state.longPressTriggered = false;
			state.mouseDownX = mouseX;
			state.mouseDownY = mouseY;
			state.longPressTimer = 0;
		} else {
			startDrag(mouseX, mouseY);
		}
	}

	function startDrag(mouseX:Float, mouseY:Float) {
		state.isHoldingMouse = false;
		state.isLongPress = false;
		state.longPressTriggered = false;

		if (state.spriteSheetMode) {
			state.isDragging = true;
			state.dragStartX = mouseX;
			state.dragStartY = mouseY;
			state.lastDragX = mouseX;
			state.lastDragY = mouseY;
			var clip = state.clipEditor.getSelectedClip();
			state.dragStartClipX = clip.clipX;
			state.dragStartClipY = clip.clipY;
			state.dragMode = 0;
			setCursor(MouseCursor.MOVE);
			return;
		}

		var note = state.clipEditor.getSelectedNote();
		if (note == null)
			return;

		var scale = state.currentConfig.scale;
		var clip = state.clipEditor.getSelectedClip();
		var sx = note.x + clip.offsX * scale;
		var sy = note.y + clip.offsY * scale;
		var sw = note.clipWidth * scale;
		var sh = note.clipHeight * scale;

		var margin = 10;
		var nearRight = Math.abs(mouseX - (sx + sw)) <= margin;
		var nearBottom = Math.abs(mouseY - (sy + sh)) <= margin;

		state.isDragging = true;
		state.dragStartX = mouseX;
		state.dragStartY = mouseY;
		state.lastDragX = mouseX;
		state.lastDragY = mouseY;

		var clip = state.clipEditor.getSelectedClip();
		state.dragStartClipX = clip.clipX;
		state.dragStartClipY = clip.clipY;
		state.dragStartClipW = clip.clipW;
		state.dragStartClipH = clip.clipH;
		state.dragStartOffsX = clip.offsX;
		state.dragStartOffsY = clip.offsY;

		switch (state.editMode) {
			case CLIP_POS:
				state.dragMode = 0;
				setCursor(MouseCursor.MOVE);
			case CLIP_SIZE:
				if (nearRight && nearBottom) {
					state.dragMode = 3;
					setCursor(MouseCursor.RESIZE_NWSE);
				} else if (nearBottom) {
					state.dragMode = 2;
					setCursor(MouseCursor.RESIZE_NS);
				} else if (nearRight) {
					state.dragMode = 1;
					setCursor(MouseCursor.RESIZE_WE);
				} else {
					state.dragMode = -1;
					setCursor(MouseCursor.ARROW);
				}
			case OFFSET:
				if (nearRight) {
					state.dragMode = 4;
					setCursor(MouseCursor.RESIZE_WE);
				} else if (nearBottom) {
					state.dragMode = 5;
					setCursor(MouseCursor.RESIZE_NS);
				} else {
					state.dragMode = 6;
					setCursor(MouseCursor.MOVE);
				}
			case CLIP_ID:
				state.dragMode = -1;
				setCursor(MouseCursor.ARROW);
			case GLOBAL_TRANSFORM:
				if (state.globalScaleMode) {
					state.dragMode = -1;
					setCursor(MouseCursor.ARROW);
				} else {
					state.dragMode = 0;
					state.dragStartOffsX = state.currentConfig.offsetX;
					state.dragStartOffsY = state.currentConfig.offsetY;
					setCursor(MouseCursor.MOVE);
				}
			default:
				state.dragMode = 0;
				setCursor(MouseCursor.MOVE);
		}
	}

	function handleMouseUp(mouseX:Float, mouseY:Float, button:MouseButton) {
		if (button != MouseButton.LEFT)
			return;
		if (Application.current.window == null)
			return;

		if (state.isPreviewScrolling) {
			state.isPreviewScrolling = false;
			setCursor(MouseCursor.ARROW);
			return;
		}

		state.isHoldingMouse = false;
		state.isLongPress = false;

		state.isDragging = false;
		setCursor(MouseCursor.ARROW);
		state.dragMode = 0;
	}

	function handleMouseMove(mouseX:Float, mouseY:Float) {
		if (!state.showEditor)
			return;
		if (Application.current.window == null)
			return;

		if (state.isPreviewScrolling) {
			var dy = state.previewScrollStartY - mouseY;
			state.previewScrollOffset = state.previewScrollStartOffset + (dy * 2);
			state.renderer.clampPreviewScroll();
			state.renderer.updateReceptorVisuals();
			state.inputHandler.setCursor(MouseCursor.MOVE);
			return;
		}

		var note = state.clipEditor.getSelectedNote();
		if (note == null)
			return;

		if (state.isHoldingMouse && !state.longPressTriggered) {
			var dx = Math.abs(mouseX - state.mouseDownX);
			var dy = Math.abs(mouseY - state.mouseDownY);
			if (dx > 5 || dy > 5) {
				state.isHoldingMouse = false;
				startDrag(state.mouseDownX, state.mouseDownY);
				return;
			}
		}

		if (state.isDragging) {
			if (state.editMode != GLOBAL_TRANSFORM
				&& !state.spriteSheetMode
				&& !state.clipEditor.isReceptorOnScreen(state.selectedIndex)) {
				return;
			}

			var scale = state.currentConfig.scale;
			var dx = (mouseX - state.dragStartX) / scale;
			var dy = (mouseY - state.dragStartY) / scale;

			if (state.spriteSheetMode) {
				var clip = state.clipEditor.getSelectedClip();
				clip.clipX = Std.int(state.dragStartClipX - dx);
				clip.clipY = Std.int(state.dragStartClipY - dy);
				state.selectedProperty = "clipX";

				var clipIndex = state.clipEditor.getClipIndexForReceptor(state.selectedIndex);
				state.clipEditor.updateClipInConfig(clipIndex, state.currentState, clip);
				state.renderer.updateReceptorVisuals();
				state.ui.updateInstructionsText();
				setCursor(MouseCursor.MOVE);
				return;
			}

			var clip = state.clipEditor.getSelectedClip();

			switch (state.editMode) {
				case CLIP_POS:
					clip.clipX = Std.int(state.dragStartClipX - dx);
					clip.clipY = Std.int(state.dragStartClipY - dy);
					state.selectedProperty = "clipX";

				case CLIP_SIZE:
					if (state.dragMode == -1)
						return;
					switch (state.dragMode) {
						case 1:
							clip.clipW = Std.int(Math.max(1, state.dragStartClipW + dx));
							state.selectedProperty = "clipW";
						case 2:
							clip.clipH = Std.int(Math.max(1, state.dragStartClipH + dy));
							state.selectedProperty = "clipH";
						case 3:
							clip.clipW = Std.int(Math.max(1, state.dragStartClipW + dx));
							clip.clipH = Std.int(Math.max(1, state.dragStartClipH + dy));
							state.selectedProperty = "clipW";
						default:
					}

				case OFFSET:
					switch (state.dragMode) {
						case 4:
							clip.offsX = Std.int(state.dragStartOffsX + dx);
							state.selectedProperty = "offsX";
						case 5:
							clip.offsY = Std.int(state.dragStartOffsY + dy);
							state.selectedProperty = "offsY";
						case 6:
							clip.offsX = Std.int(state.dragStartOffsX + dx);
							clip.offsY = Std.int(state.dragStartOffsY + dy);
							state.selectedProperty = "offsX";
						default:
					}

				case GLOBAL_TRANSFORM:
					if (state.globalScaleMode)
						return;
					state.currentConfig.offsetX = Std.int(state.dragStartOffsX + (dx * scale));
					state.currentConfig.offsetY = Std.int(state.dragStartOffsY + (dy * scale));
					state.renderer.updateGlobalTransform();
					setCursor(MouseCursor.MOVE);
					return;
				default:
					return;
			}

			var clipIndex = state.clipEditor.getClipIndexForReceptor(state.selectedIndex);
			state.clipEditor.updateClipInConfig(clipIndex, state.currentState, clip);
			state.renderer.updateReceptorVisuals();
			state.ui.updateInstructionsText();

			switch (state.editMode) {
				case CLIP_POS:
					setCursor(MouseCursor.MOVE);
				case CLIP_SIZE:
					switch (state.dragMode) {
						case 1: setCursor(MouseCursor.RESIZE_WE);
						case 2: setCursor(MouseCursor.RESIZE_NS);
						case 3: setCursor(MouseCursor.RESIZE_NWSE);
						default:
					}
				case OFFSET:
					switch (state.dragMode) {
						case 4: setCursor(MouseCursor.RESIZE_WE);
						case 5: setCursor(MouseCursor.RESIZE_NS);
						case 6: setCursor(MouseCursor.MOVE);
						default:
					}
				default:
			}
		} else {
			if (!state.spriteSheetMode) {
				if (state.editMode == GLOBAL_TRANSFORM) {
					setCursor(state.globalScaleMode ? MouseCursor.ARROW : MouseCursor.MOVE);
					return;
				}

				var clip = state.clipEditor.getSelectedClip();
				var scale = state.currentConfig.scale;
				var sx = note.x + clip.offsX * scale;
				var sy = note.y + clip.offsY * scale;
				var sw = note.clipWidth * scale;
				var sh = note.clipHeight * scale;
				var margin = 10;

				var nearRight = Math.abs(mouseX - (sx + sw)) <= margin;
				var nearBottom = Math.abs(mouseY - (sy + sh)) <= margin;
				var inSprite = mouseX >= sx && mouseX <= sx + sw && mouseY >= sy && mouseY <= sy + sh;

				if (inSprite && state.editMode != CLIP_ID) {
					switch (state.editMode) {
						case CLIP_POS:
							setCursor(MouseCursor.MOVE);
						case CLIP_SIZE:
							if (nearRight && nearBottom)
								setCursor(MouseCursor.RESIZE_NWSE);
							else if (nearBottom)
								setCursor(MouseCursor.RESIZE_NS);
							else if (nearRight)
								setCursor(MouseCursor.RESIZE_WE);
							else
								setCursor(MouseCursor.ARROW);
						case OFFSET:
							if (nearRight)
								setCursor(MouseCursor.RESIZE_WE);
							else if (nearBottom)
								setCursor(MouseCursor.RESIZE_NS);
							else
								setCursor(MouseCursor.MOVE);
						default:
							setCursor(MouseCursor.ARROW);
					}
				} else {
					setCursor(MouseCursor.ARROW);
				}
			} else {
				var scale = state.currentConfig.scale;
				var sx = note.x;
				var sy = note.y;
				var sw = note.clipWidth * scale;
				var sh = note.clipHeight * scale;
				var inSprite = mouseX >= sx && mouseX <= sx + sw && mouseY >= sy && mouseY <= sy + sh;
				setCursor(inSprite ? MouseCursor.MOVE : MouseCursor.ARROW);
			}
		}
	}

	function handleMouseWheel(deltaX:Float, deltaY:Float, mode:MouseWheelMode) {
		if (!state.showEditor)
			return;

		if (state.isAltPressed) {
			var amount = deltaY > 0 ? (state.isCtrlPressed ? 10 : 1) : (state.isCtrlPressed ? -10 : -1);
			state.maniaManager.adjustGap(amount);
			return;
		}

		if (state.isShiftPressed && state.globalScaleMode) {
			state.currentConfig.scale += deltaY < 0 ? -0.05 : 0.05;
			if (state.currentConfig.scale < 0.1)
				state.currentConfig.scale = 0.1;
			state.renderer.updateGlobalTransform();
			return;
		}

		if (deltaY > 0) {
			if (state.spriteSheetMode)
				state.clipEditor.selectNextIndex();
			else
				state.clipEditor.toggleState(1);
		} else if (deltaY < 0) {
			if (state.spriteSheetMode)
				state.clipEditor.selectPreviousIndex();
			else
				state.clipEditor.toggleState(-1);
		}
	}
}


@:publicFields
class NoteskinEditor {
	var disposed(default, null):Bool;

	var roof(default, null):CustomDisplay;
	var display(default, null):CustomDisplay;
	var view(default, null):CustomDisplay;

	var clipEditor:NoteskinEditorClipEditor;
	var inputHandler:NoteskinEditorInputHandler;
	var maniaManager:NoteskinEditorManiaManager;
	var renderer:NoteskinEditorRenderer;
	var ui:NoteskinEditorUI;

	var currentSkin:String = "default";
	var currentManiaIndex:Int = 3;
	var availableManiaConfigs:Array<NoteskinConfig> = [];
	var createManiaPopupActive:Bool = false;
	var createManiaInput:String = "";
	var createManiaError:String = "";
	var createManiaKeyCount:Int = 0;
	var confirmationPopupType:ConfirmationPopupType = NONE;
	var currentState:EditState = IDLE;
	var currentReceptorIndex:Int = 0;
	var currentLane:Int = 0;
	var selectedIndex:Int = 0;
	var maxReceptors:Int = 4;
	var editMode:EditMode = CLIP_POS;
	var isCtrlPressed:Bool = false;
	var isShiftPressed:Bool = false;
	var isAltPressed:Bool = false;
	var isRPressed:Bool = false;
	var globalScaleMode:Bool = false;

	var noteskinHandle:NoteskinHandle;
	var noteskinData:NoteskinData;
	var currentConfig:NoteskinConfig;
	var currentSkinName:String = "default";

	static var noteBuf:Buffer<Note>;
	static var noteProg:CustomProgram;

	static var backgroundBuf:Buffer<GridBackgroundSprite>;
	static var backgroundProg:CustomProgram;
	static var backgroundSprites:Array<GridBackgroundSprite> = [];
	static var backgroundTexture:Texture;
	static inline var BACKGROUND_TEXTURE_NAME:String = "editorGridBgTexV2";

	static var receptorGridBuf:Buffer<RepeatSprite>;
	static var receptorGridProg:CustomProgram;

	var gridSprites:Array<RepeatSprite> = [];

	static var gridBuf:Buffer<RepeatSprite>;
	static var gridProg:CustomProgram;

	var strumline:Strumline;

	static var sustainBuf:Buffer<Sustain>;
	static var sustainProg:CustomProgram;

	var sustainSprites:Array<Sustain> = [];
	static var sustainPool:Array<Sustain> = [];
	var showSustainPreview:Bool = false;
	var sustainRotations:Array<Float> = [];

	var saveButtonBox:RepeatSprite = null;

	static var saveButtonText:Text = null;

	var importButtonBox:RepeatSprite = null;

	static var importButtonText:Text = null;

	var importButton18KBox:RepeatSprite = null;

	static var importButton18KText:Text = null;

	var switchNoteskinButtonBox:RepeatSprite = null;

	static var switchNoteskinButtonText:Text = null;
	static inline var SAVE_BUTTON_WIDTH:Int = 115;
	static inline var IMPORT_BUTTON_WIDTH:Int = 130;
	static inline var IMPORT_BUTTON_18K_WIDTH:Int = 150;
	static inline var SWITCH_NOTESKIN_BUTTON_WIDTH:Int = 145;
	static inline var IMPORT_BUTTON_HEIGHT:Int = 30;

	var guiButtons:Array<{box:RepeatSprite, sprite:NoteskinGUISprite, action:String}> = [];
	var guiBackground:RepeatSprite = null;
	var guiLeftBackground:RepeatSprite = null;

	static var guiStateText:Text = null;

	var showInstructionsPopup:Bool = false;

	var showEditor:Bool = false;
	var selectedProperty:String = "clipX";
	var propertyValue:Int = 0;
	var editingValue:Bool = false;
	var needsRender:Bool = false;
	var popupBackground:RepeatSprite = null;
	var instructionsBackground:RepeatSprite = null;

	var isDragging:Bool = false;
	var dragStartX:Float = 0;
	var dragStartY:Float = 0;
	var lastDragX:Float = 0;
	var lastDragY:Float = 0;
	var dragStartClipX:Int = 0;
	var dragStartClipY:Int = 0;
	var dragStartClipW:Int = 0;
	var dragStartClipH:Int = 0;
	var dragStartOffsX:Int = 0;
	var dragStartOffsY:Int = 0;
	var dragMode:Int = 0;

	var isHoldingMouse:Bool = false;
	var isLongPress:Bool = false;
	var longPressTimer:Float = 0;
	var longPressThreshold:Float = 400;
	var mouseDownX:Float = 0;
	var mouseDownY:Float = 0;
	var spriteSheetMode:Bool = false;
	var longPressTriggered:Bool = false;
	var spritesheetSelectedIndex:Int = -1;

	var previewScrollOffset:Float = 0.0;
	var backgroundScrollX:Float = 0.0;
	var backgroundScrollY:Float = 0.0;
	var isPreviewScrolling:Bool = false;
	var previewScrollStartY:Float = 0.0;
	var previewScrollStartOffset:Float = 0.0;

	static inline var SPRITESHEET_VIEW_OFFSET:Int = 300;

	static inline var GRID_TEXTURE_NAME:String = "gridTexV2";
	static inline var RECEPTOR_GRID_TEXTURE_NAME:String = "receptorGridTexV2";
	static inline var GUI_TEXTURE_NAME:String = "guiButtonsTexV2";

	static var instructionsText:Text;

	static var guiSpriteBuf:Buffer<NoteskinGUISprite> = null;
	static var guiSpriteProg:CustomProgram = null;
	static var guiTexture:Texture = null;

	var guiSprites:Array<NoteskinGUISprite> = [];

	static var guiTextureLoaded:Bool = false;

	public function new() {
		maniaManager = new NoteskinEditorManiaManager(this);
		renderer = new NoteskinEditorRenderer(this);
		clipEditor = new NoteskinEditorClipEditor(this);
		ui = new NoteskinEditorUI(this);
		inputHandler = new NoteskinEditorInputHandler(this);

		maniaManager.loadNoteskin("default");
	}

	public function init(roof:CustomDisplay, display:CustomDisplay, view:CustomDisplay) {
		disposed = false;

		this.roof = roof;
		this.display = display;
		this.view = view;

		NoteskinEditorRenderer.showPrograms(view);

		ui.initInstructionsText();

		show();

		inputHandler.addEvents();
	}

	function setImportButtonLabelsAlpha(alpha:Float) {
		if (saveButtonText != null)
			saveButtonText.alpha = alpha;
		if (importButtonText != null)
			importButtonText.alpha = alpha;
		if (importButton18KText != null)
			importButton18KText.alpha = alpha;
		if (switchNoteskinButtonText != null)
			switchNoteskinButtonText.alpha = alpha;
	}

	public function toggleEditor() {
		showEditor = !showEditor;
		if (showEditor) {
			if (noteskinHandle != null && !noteskinHandle.loaded) {
				noteskinHandle.loadTexture();
			}

			if (strumline == null) {
				NoteskinEditorRenderer.initStaticReceptors(this);
			}
			if (saveButtonBox == null) {
				renderer.createImportButton();
			}

			NoteskinEditorRenderer.showPrograms(view);

			spriteSheetMode = false;
			spritesheetSelectedIndex = -1;
			showSustainPreview = false;
			renderer.updateReceptorVisuals();

			for (btn in guiButtons) {
				if (btn.box != null)
					btn.box.c.aF = 0.7;
			}
			for (s in guiSprites) {
				s.alpha = 0.85;
				if (guiSpriteBuf != null)
					guiSpriteBuf.updateElement(s);
			}
			if (guiSpriteBuf != null)
				guiSpriteBuf.update();
			if (guiStateText != null)
				guiStateText.alpha = 1;
			if (guiBackground != null)
				guiBackground.c.aF = 0.7;
			if (guiLeftBackground != null)
				guiLeftBackground.c.aF = 0.7;
			ui.updateInstructionsText();

			if (saveButtonBox != null) {
				saveButtonBox.c.aF = 0.85;
				gridBuf.updateElement(saveButtonBox);
			}
			if (importButtonBox != null) {
				importButtonBox.c.aF = 0.85;
				gridBuf.updateElement(importButtonBox);
			}
			if (importButton18KBox != null) {
				importButton18KBox.c.aF = 0.85;
				gridBuf.updateElement(importButton18KBox);
			}
			if (switchNoteskinButtonBox != null) {
				switchNoteskinButtonBox.c.aF = 0.85;
				gridBuf.updateElement(switchNoteskinButtonBox);
			}
			setImportButtonLabelsAlpha(1);
		} else {
			for (s in guiSprites) {
				s.alpha = 0;
				if (guiSpriteBuf != null)
					guiSpriteBuf.updateElement(s);
			}
			if (guiSpriteBuf != null)
				guiSpriteBuf.update();
			if (guiStateText != null)
				guiStateText.alpha = 0;
			if (instructionsText != null) {
				instructionsText.alpha = 0;
			}
			if (showInstructionsPopup) {
				ui.hideInstructionsPopup();
			}

			setImportButtonLabelsAlpha(0);

			for (btn in guiButtons) {
				if (btn.box != null)
					btn.box.c.aF = 0;
			}
			if (guiBackground != null)
				guiBackground.c.aF = 0;
			if (guiLeftBackground != null)
				guiLeftBackground.c.aF = 0;
			if (saveButtonBox != null)
				saveButtonBox.c.aF = 0;
			if (importButtonBox != null)
				importButtonBox.c.aF = 0;
			if (importButton18KBox != null)
				importButton18KBox.c.aF = 0;
			if (switchNoteskinButtonBox != null)
				switchNoteskinButtonBox.c.aF = 0;
			if (gridBuf != null)
				gridBuf.update();

			inputHandler.setCursor(MouseCursor.ARROW);
			isDragging = false;
			isHoldingMouse = false;
			isLongPress = false;
			longPressTriggered = false;
			spriteSheetMode = false;
			spritesheetSelectedIndex = -1;
			showSustainPreview = false;
		}
	}

	public static function preInit(display:CustomDisplay, view:CustomDisplay) {
		NoteskinEditorRenderer.initStaticBuffers();

		var handle = NoteskinManager.get("default");
		if (handle != null) {
			if (!handle.loaded)
				handle.loadTexture();
			NoteskinEditorRenderer.initStaticRendering(handle);
		}

		NoteskinEditorRenderer.initStaticGUISprites();
		NoteskinEditorRenderer.initStaticGridSprites();
		NoteskinEditorRenderer.initStaticTexts(display);

		NoteskinEditorRenderer.showPrograms(view);
		NoteskinEditorRenderer.hidePrograms(view);

		if (NoteskinEditor.saveButtonText != null)
			NoteskinEditor.saveButtonText.removeProgram();
		if (NoteskinEditor.importButtonText != null)
			NoteskinEditor.importButtonText.removeProgram();
		if (NoteskinEditor.importButton18KText != null)
			NoteskinEditor.importButton18KText.removeProgram();
		if (NoteskinEditor.switchNoteskinButtonText != null)
			NoteskinEditor.switchNoteskinButtonText.removeProgram();
		if (NoteskinEditor.guiStateText != null)
			NoteskinEditor.guiStateText.removeProgram();
		if (NoteskinEditor.instructionsText != null)
			NoteskinEditor.instructionsText.removeProgram();
	}

	public function dispose() {
		inputHandler.removeEvents();

		if (showEditor)
			toggleEditor();

		if (popupBackground != null) {
			gridBuf.removeElement(popupBackground);
			popupBackground = null;
		}

		if (guiButtons != null) {
			for (btn in guiButtons) {
				if (btn.box != null) {
					gridBuf.removeElement(btn.box);
				}
			}
			guiButtons = [];
		}
		if (guiBackground != null) {
			gridBuf.removeElement(guiBackground);
			guiBackground = null;
		}
		if (guiLeftBackground != null) {
			gridBuf.removeElement(guiLeftBackground);
			guiLeftBackground = null;
		}
		if (guiSprites != null) {
			for (s in guiSprites) {
				if (guiSpriteBuf != null)
					guiSpriteBuf.removeElement(s);
			}
			guiSprites = [];
		}
		if (guiSpriteProg != null) {
			if (view != null && guiSpriteProg.isIn(view))
				view.removeProgram(guiSpriteProg);
		}
		if (guiStateText != null) {
			guiStateText.removeProgram();
		}
		if (instructionsBackground != null) {
			gridBuf.removeElement(instructionsBackground);
			instructionsBackground = null;
		}

		if (saveButtonBox != null) {
			gridBuf.removeElement(saveButtonBox);
			saveButtonBox = null;
		}
		if (saveButtonText != null) {
			saveButtonText.removeProgram();
		}
		if (importButtonBox != null) {
			gridBuf.removeElement(importButtonBox);
			importButtonBox = null;
		}
		if (importButtonText != null) {
			importButtonText.removeProgram();
		}
		if (importButton18KBox != null) {
			gridBuf.removeElement(importButton18KBox);
			importButton18KBox = null;
		}
		if (importButton18KText != null) {
			importButton18KText.removeProgram();
		}
		if (switchNoteskinButtonBox != null) {
			gridBuf.removeElement(switchNoteskinButtonBox);
			switchNoteskinButtonBox = null;
		}
		if (switchNoteskinButtonText != null) {
			switchNoteskinButtonText.removeProgram();
		}

		NoteskinEditorRenderer.hidePrograms(view);

		if (strumline != null) {
			for (i in 0...strumline.length) {
				if (noteBuf != null)
					noteBuf.removeElement(strumline.receptors[i].note);
			}
		}
		if (sustainSprites != null) {
			for (s in sustainSprites) {
				if (s != null && sustainBuf != null) {
					sustainBuf.removeElement(s);
					NoteskinEditor.sustainPool.push(s);
				}
			}
		}
		if (gridSprites != null) {
			for (sprite in gridSprites) {
				if (sprite != null && receptorGridBuf != null)
					receptorGridBuf.removeElement(sprite);
			}
		}


		if (strumline != null) {
			strumline.dispose();
			strumline = null;
		}
		if (sustainSprites != null) {
			sustainSprites = [];
		}
		if (gridSprites != null) {
			gridSprites = [];
		}

		if (instructionsText != null) {
			instructionsText.removeProgram();
		}

		display = null;
		view = null;
		roof = null;

		disposed = true;
	}

	public function show() {
		if (!showEditor)
			toggleEditor();
	}

	public function hide() {
		if (showEditor)
			toggleEditor();
	}

	public function update(deltaTime:Float) {
		if (createManiaPopupActive) {
			ui.renderCreateManiaPopup();
			return;
		}

		if (confirmationPopupType != NONE) {
			ui.renderConfirmationPopup();
			return;
		}

		if (showInstructionsPopup)
			return;

		if (backgroundSprites.length > 0 && backgroundBuf != null) {
			backgroundScrollX += deltaTime / 20;
			backgroundScrollY += deltaTime / 20;

			var S:Float = Main.INITIAL_WIDTH;
			if (Main.INITIAL_HEIGHT > S)
				S = Main.INITIAL_HEIGHT;
			S = Math.ceil(S);

			var wrapX = backgroundScrollX % S;
			if (wrapX < 0)
				wrapX += S;
			var wrapY = backgroundScrollY % S;
			if (wrapY < 0)
				wrapY += S;

			var ox = [0.0, -S, 0.0, -S];
			var oy = [0.0, 0.0, -S, -S];
			for (i in 0...backgroundSprites.length) {
				backgroundSprites[i].x = wrapX + ox[i];
				backgroundSprites[i].y = wrapY + oy[i];
				backgroundBuf.updateElement(backgroundSprites[i]);
			}
		}

		if (!isPreviewScrolling) {
			var before = previewScrollOffset;
			renderer.clampPreviewScroll();
			if (previewScrollOffset != before) {
				var lerpFactor = Math.min(1.0, deltaTime * 12.0);
				previewScrollOffset = before + (previewScrollOffset - before) * lerpFactor;
				renderer.updateReceptorVisuals();
			}
		}

		if (isHoldingMouse && !longPressTriggered && !isDragging) {
			longPressTimer += deltaTime;
			if (longPressTimer >= longPressThreshold) {
				longPressTriggered = true;
				isHoldingMouse = false;

				if (spriteSheetMode) {
					spriteSheetMode = false;
					spritesheetSelectedIndex = -1;
					inputHandler.setCursor(MouseCursor.ARROW);
					renderer.updateReceptorVisuals();
					ui.updateInstructionsText();
				} else {
					clipEditor.toggleSpritesheetMode();
				}
			}
		}
	}
}
