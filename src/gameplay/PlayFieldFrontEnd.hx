package gameplay;



@:publicFields
class PlayFieldFrontEnd {
	var parent(default, null):PlayField;

	var field(default, null):Field;

	var countdownDisp(default, null):CountdownDisplay;

	#if linc_luajit_funkinview
	var funkinviewlua(default, null):FunkinViewLua;
	#end

	function new(parent:PlayField) {
		this.parent = parent;
	}


	function build(chartPath:String) {
		field = new Field(parent);

		CountdownDisplay.init(parent.roof);
		countdownDisp = new CountdownDisplay();
		countdownDisp.setupSounds();

		#if linc_luajit_funkinview
		funkinviewlua = new FunkinViewLua(parent, chartPath, Chart.header);
		#end
	}


	inline function luaCall(fname:String, args:haxe.Rest<Dynamic>) {
		#if linc_luajit_funkinview
		if (funkinviewlua != null)
			funkinviewlua.callFunction(fname, ...args);
		#end
	}

	inline function luaCallStop(fname:String, args:haxe.Rest<Dynamic>):Bool {
		#if linc_luajit_funkinview
		if (funkinviewlua != null)
			return funkinviewlua.callFunction(fname, ...args)[0] == FunkinViewLua.Function_Stop;
		#end
		return false;
	}


	function update(deltaTime:Float) {
		if (field != null)
			field.update(deltaTime);
		if (countdownDisp != null)
			countdownDisp.update(deltaTime);
	}

	function updateCamera(deltaTime:Float) {
		if (field != null)
			field.updateCamera(deltaTime);
	}

	function render() {
		if (field != null)
			field.render();
	}

	function dispose() {
		if (field != null) {
			field.dispose();
			field = null;
		}
		if (countdownDisp != null) {
			countdownDisp.dispose();
			countdownDisp = null;
		}
		#if linc_luajit_funkinview
		if (funkinviewlua != null) {
			funkinviewlua.callFunction('dispose', null);
			funkinviewlua.callFunction('disposePost', null);
			funkinviewlua.callFunction('postDispose', null);
			funkinviewlua.dispose();
			funkinviewlua = null;
		}
		#end
	}
}
