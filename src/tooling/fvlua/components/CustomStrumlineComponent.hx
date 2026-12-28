package tooling.fvlua.components;

#if linc_luajit_funkinview
import llua.Lua;
#end

using StringTools;








@:publicFields
class CustomStrumlineComponent extends LuaComponentObject {

	#if linc_luajit_funkinview

	var customStrumlineX:Array<Float> = new Array<Float>();
	var customStrumlineY:Array<Float> = new Array<Float>();

	public function new(_parent:FunkinViewLua) {
		super(_parent);

		for (i in 0...1 << 8) {
			customStrumlineX[i] = -9999;
			customStrumlineY[i] = -9999;
		}
	}

	static inline function getF(obj:Dynamic, field:String):Float {
		return Reflect.getProperty(obj, field);
	}

	static inline function setF(obj:Dynamic, field:String, value:Float):Void {
		Reflect.setProperty(obj, field, value);
	}

	override public function addCallbacksList(vm:FunkinViewLuaScript):Void {
		vm.addCallback('changeStrumlineMania', function(id:Int, mania:Int) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return FunkinViewLua.Function_Stop;

			var absoluteMania = Chart.header.mania;
			if (mania < 1 || mania > absoluteMania) {
				FunkinViewLua.error('Can\'t do that - mania $mania is outside the chart\'s absolute mania range (1 - $absoluteMania).');
				return FunkinViewLua.Function_Stop;
			}

			var oldMania = strumline.length;
			if (mania == oldMania)
				return FunkinViewLua.Function_Continue;

			if (mania < oldMania) {
				for (i in mania...oldMania)
					NoteSystem.notesBuf.removeElement(strumline.receptors[i].note);
				strumline.length = mania;
			} else {
				strumline.length = mania;
				for (i in oldMania...mania) {
					var note = strumline.receptors[i].note;
					note.scale = strumline.scale;
					note.mania_for_clipruntimehelper = mania;
					setF(note, "x", arrowLayoutX(strumline, i));
					setF(note, "y", arrowLayoutY(strumline));
					note.reset();
					NoteSystem.notesBuf.addElement(note);
				}
			}

			playField.noteSystem.rebuildMovementLUTs();
			try
				NoteSystem.notesBuf.update()
			catch (e:Dynamic) {}

			return FunkinViewLua.Function_Continue;
		});

		vm.addCallback('getStrumlineMania', function(id:Int) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return 0;
			return strumline.length;
		});

		vm.addCallback('getAbsoluteMania', function() {
			return Chart.header.mania;
		});

		vm.addCallback('getStrumlineCount', function() {
			var ns = playField.noteSystem;
			if (ns == null || ns.strumlines == null)
				return 0;
			return ns.strumlines.length;
		});

		vm.addCallback('setStrumlinePos', function(id:Int, x:Float, y:Float) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return FunkinViewLua.Function_Stop;

			setF(strumline, "x", x);
			setF(strumline, "y", y);

			if (customStrumlineX[id] == -9999 || customStrumlineY[id] == -999) {
				customStrumlineX[id] = x;
				customStrumlineY[id] = y;
			}

			playField.noteSystem.rebuildMovementLUTs();
			return FunkinViewLua.Function_Continue;
		});

		vm.addCallback('getStrumlinePosX', function(id:Int) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return 0.0;
			return getF(strumline, "x");
		});

		vm.addCallback('getStrumlinePosY', function(id:Int) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return 0.0;
			return getF(strumline, "y");
		});

		vm.addCallback('getStrumlineGap', function(id:Int) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return 0.0;
			return getF(strumline, "gap");
		});

		vm.addCallback('setStrumlineGap', function(id:Int, value:Float) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return FunkinViewLua.Function_Stop;

			setF(strumline, "gap", value);
			playField.noteSystem.rebuildMovementLUTs();
			return FunkinViewLua.Function_Continue;
		});

		vm.addCallback('getStrumlineScale', function(id:Int) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return 0.0;
			return strumline.scale;
		});

		vm.addCallback('setStrumlineScale', function(id:Int, value:Float) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return FunkinViewLua.Function_Stop;

			strumline.scale = value;
			return FunkinViewLua.Function_Continue;
		});

		vm.addCallback('getStrumlineArrowOffsetX', function(id:Int, index:Int) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return 0.0;
			var note = resolveArrowNote(strumline, index);
			if (note == null)
				return 0.0;
			return getF(note, "x") - arrowLayoutX(strumline, index);
		});

		vm.addCallback('getStrumlineArrowOffsetY', function(id:Int, index:Int) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return 0.0;
			var note = resolveArrowNote(strumline, index);
			if (note == null)
				return 0.0;
			return getF(note, "y") - arrowLayoutY(strumline);
		});

		vm.addCallback('setStrumlineArrowOffset', function(id:Int, index:Int, x:Float, y:Float) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return FunkinViewLua.Function_Stop;
			var note = resolveArrowNote(strumline, index);
			if (note == null)
				return FunkinViewLua.Function_Stop;

			setF(note, "x", arrowLayoutX(strumline, index) + x);
			setF(note, "y", arrowLayoutY(strumline) + y);
			return FunkinViewLua.Function_Continue;
		});

		vm.addCallback('setStrumlineArrowOffsetX', function(id:Int, index:Int, x:Float) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return FunkinViewLua.Function_Stop;
			var note = resolveArrowNote(strumline, index);
			if (note == null)
				return FunkinViewLua.Function_Stop;

			setF(note, "x", arrowLayoutX(strumline, index) + x);
			return FunkinViewLua.Function_Continue;
		});

		vm.addCallback('setStrumlineArrowOffsetY', function(id:Int, index:Int, y:Float) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return FunkinViewLua.Function_Stop;
			var note = resolveArrowNote(strumline, index);
			if (note == null)
				return FunkinViewLua.Function_Stop;

			setF(note, "y", arrowLayoutY(strumline) + y);
			return FunkinViewLua.Function_Continue;
		});

		vm.addCallback('resetStrumlineArrowOffsets', function(id:Int) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return FunkinViewLua.Function_Stop;

			for (i in 0...strumline.length) {
				var note = resolveArrowNote(strumline, i);
				if (note == null)
					continue;
				setF(note, "x", arrowLayoutX(strumline, i));
				setF(note, "y", arrowLayoutY(strumline));
			}
			return FunkinViewLua.Function_Continue;
		});

		vm.addCallback('getStrumlineArrowOffsetRot', function(id:Int, index:Int) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return 0.0;
			var note = resolveArrowNote(strumline, index);
			if (note == null)
				return 0.0;
			return note.r;
		});

		vm.addCallback('setStrumlineArrowOffsetRot', function(id:Int, index:Int, value:Float) {
			var strumline = resolveStrumline(id);
			if (strumline == null)
				return FunkinViewLua.Function_Stop;
			var note = resolveArrowNote(strumline, index);
			if (note == null)
				return FunkinViewLua.Function_Stop;

			note.r = value;
			return FunkinViewLua.Function_Continue;
		});


		Lua.getglobal(vm.vm, 'pausePost');
		var scriptOwnsPausePost = (Lua.type(vm.vm, -1) == Lua.LUA_TFUNCTION);
		Lua.pop(vm.vm, 1);
		if (!scriptOwnsPausePost) {
			vm.addCallback('pausePost', function() {
				reassertCustomPositions(true);
				return FunkinViewLua.Function_Continue;
			});
		}
	}

	function resolveStrumline(id:Int):Strumline {
		var ns = playField.noteSystem;
		if (ns == null || ns.strumlines == null) {
			FunkinViewLua.error("Can't do that - the note system isn't ready yet. Call this from createPost, not create.");
			return null;
		}
		if (id < 0 || id >= ns.strumlines.length) {
			FunkinViewLua.error('Can\'t do that - Strumline $id is null (there are ${ns.strumlines.length} strumlines).');
			return null;
		}
		var strumline = ns.strumlines[id];
		if (strumline == null) {
			FunkinViewLua.error('Can\'t do that - Strumline $id is null.');
			return null;
		}
		return strumline;
	}

	function resolveArrowNote(strumline:Strumline, index:Int):Note {
		if (index < 0 || index >= strumline.length) {
			FunkinViewLua.error('Can\'t do that - arrow index $index is out of range for a strumline with ${strumline.length} arrows.');
			return null;
		}
		var receptor = strumline.receptors[index];
		if (receptor == null || receptor.note == null) {
			FunkinViewLua.error('Can\'t do that - arrow $index is null on this strumline.');
			return null;
		}
		return receptor.note;
	}

	inline function arrowLayoutX(strumline:Strumline, index:Int):Float {
		return getF(strumline, "x") + getF(strumline, "gap") * index + strumline.offsetX;
	}

	inline function arrowLayoutY(strumline:Strumline):Float {
		return getF(strumline, "y") + strumline.offsetY;
	}

	function reassertCustomPositions(rebuildLUTs:Bool):Void {
		if (customStrumlineX == null || customStrumlineY == null)
			return;
		var ns = playField.noteSystem;
		if (ns == null || ns.strumlines == null)
			return;

		var moved = false;
		for (id in 0...customStrumlineX.length) {
			if (id < 0 || id >= ns.strumlines.length)
				continue;
			var strumline = ns.strumlines[id];
			if (strumline == null)
				continue;
			var wantX = customStrumlineX[id];
			var wantY = customStrumlineY[id];
			if (wantX != -9999 && getF(strumline, "x") != wantX) {
				setF(strumline, "x", wantX);
				moved = true;
			}
			if (wantY != -9999 && getF(strumline, "y") != wantY) {
				setF(strumline, "y", wantY);
				moved = true;
			}
		}

		if (moved && rebuildLUTs)
			ns.rebuildMovementLUTs();
	}

	override public function updateVariablesList(vm:FunkinViewLuaScript):Void {
		reassertCustomPositions(true);
	}

	override public function dispose():Void {
		if (customStrumlineX != null) {
			while (customStrumlineX.length != 0) customStrumlineX.pop();
			customStrumlineX = null;
		}
		if (customStrumlineY != null) {
			while (customStrumlineY.length != 0) customStrumlineY.pop();
			customStrumlineY = null;
		}
		super.dispose();
	}
	#end
}
