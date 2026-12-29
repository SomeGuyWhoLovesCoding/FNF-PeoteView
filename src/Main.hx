package;

import lime.graphics.RenderContext;
import lime.ui.MouseButton;
import sys.io.File;
import sys.io.FileOutput;
import haxe.CallStack;
import lime.app.Application;
import lime.ui.Window;
import lime.ui.KeyCode;
import lime.ui.KeyModifier;
import menus.handler.MenuInput;

@:publicFields
class Main extends Application {
	static inline var BUILD = 1;

	static inline var INITIAL_WIDTH = 1280;

	static inline var INITIAL_HEIGHT = 720;

	static inline var STRUMLINE_COUNT = 2;
	static var VARIABLE_WIDTH(get, never):Int;
	static var VARIABLE_HEIGHT(get, never):Int;

	inline static function get_VARIABLE_WIDTH() {
		return current.peoteView.width;
	}

	inline static function get_VARIABLE_HEIGHT() {
		return current.peoteView.height;
	}

	static var UP_TO_DATE:Bool = false;

	private var _started(default, null):Bool;

	override function onWindowCreate():Void {
		var titleBarColor:Color = SaveData.state.graphics.customTitleBarColor;

		UP_TO_DATE = Tools.checkForUpdates();

		#if (windows && customtitlebar)
		Titlebar.setTitlebarColor(titleBarColor.r, titleBarColor.g, titleBarColor.b);
		Titlebar.setTitleFontColor(255, 255, 255);
		Titlebar.setPrimaryButtonImage("assets/system/WM/maximize.png");
		Titlebar.setSecondaryButtonImage("assets/system/WM/maximize.png");
		Titlebar.setTitleFont("Inconsolata SemiBold", 'assets/fonts/ttfs/inconsolata.ttf', 16);
		Titlebar.setButtonFontColor(255, 255, 255);
		Titlebar.initialize();
		Titlebar.redrawWindow();
		#end

		#if chart_test
		haxe.Timer.delay(function() {
			Chart.load("assets/songs/god-eater");
			var len = File.getLength();
			File.setEditorMode(true);
			trace('Chart Length ' + Int128.toStr(len));
			var noteCount = Int128.toInt64(len);
			var i:Int64 = 0;
			while (i < noteCount) {
				var note = File.getNote(i);
				var noteTime = MetaNote.metaNotePositionToSongTime(note.position);
				i++;
			}
			var insertTime:Float = 0;
			var removalTime:Float = 0;

			for (i in 0...1000) {
				var stamp = haxe.Timer.stamp();
				var stamp2 = haxe.Timer.stamp();
				for (i in 0...20) {
					var pos:Float = 0.0 + 200.0 * i;
					var dur:Float = 200.0;
					var ind = i % 9;
					var typ = 1;
					File.addNote(pos, dur, ind, typ, typ == 0 ? 0 : 1);
				}
				insertTime += haxe.Timer.stamp() - stamp2;
				var stamp3 = haxe.Timer.stamp();
			}
			Sys.println('Total insert time: ' + ((insertTime * 1000) / 1) + 'ms');
			Sys.println('Total removal time: ' + ((removalTime * 1000) / 1) + 'ms');
			File.setEditorMode(false);
			Chart.destroy();
		}, 8000);
		#end

		switch (window.context.type) {
			case WEBGL, OPENGL, OPENGLES:
				try
					startSample(window)
				catch (_)
					trace(CallStack.toString(CallStack.exceptionStack()), _);
			default:
				throw("Sorry, only works with OpenGL.");
		}
	}

	static var songChosen:String = "";

	static var songExitState:StateSelection = MAIN_MENU;

	static public dynamic function uponSongExit() {
		switchState(songExitState);
	}

	static public function switchState(newState:StateSelection, skipTransition:Bool = false) {
		current.stateMachine.switchState(newState);
	}

	static var current:Main;

	var peoteView:PeoteView;

	static var conductor:Conductor;

	var bottomDisplay:CustomDisplay;
	var middleDisplay:CustomDisplay;
	var topDisplay:CustomDisplay;

	var currentState(get, never):StateSelection;

	inline function get_currentState() {
		return stateMachine != null ? stateMachine.current : NONE;
	}

	var stateMachine:StateMachine;
	var mainMenu:MainMenu;
	var playField:PlayField;
	var noteskinEditor:NoteskinEditor;
	var editorMenu:EditorMenu;

	var optionsMenu(default, null):OptionsMenu;
	var freeplayMenu(default, null):FreeplayMenu;
	var storyMenu(default, null):StoryMenu;

	var controls(default, null):Controls;

	var mouseDown:(Float, Float, MouseButton) -> Void;

	static var _lastCrashKey:String = "";

	static function logCrash(where:String, e:Dynamic) {
		var key = '$where|' + Std.string(e);
		if (key == _lastCrashKey)
			return;
		_lastCrashKey = key;
		var msg = '[$where] ' + Std.string(e) + '\n' + CallStack.toString(CallStack.exceptionStack());
		try {
			var out = sys.io.File.append('crashlog.txt');
			out.writeString(Date.now().toString() + ' ' + msg + '\n');
			out.close();
		} catch (_) {
		}
	}

	var sound_scrollIdx:Int;
	var sound_confIdx:Int;
	var sound_cancelIdx:Int;
	var sound_hitsIdx:Int;

	var upscale:Bool = false;

	public function startSample(window:Window) {
		current = this;

		SaveData.init(window);




		peoteView = new PeoteView(window);
		peoteView.clearDepth = false;
		TextureSystem.processQueue();

		controls = new Controls();

		stateMachine = new StateMachine(window, controls);
		stateMachine.createState = stateCreate;
		stateMachine.destroyState = stateDestroy;

		#if (!html5)
		trace("Is es3? " + PeoteGL.Version.isES3);
		if (PeoteGL.Version.isES3)
			window.context.gl.disable(0x8DB9);
		#end

		peoteView.start();


		trace("createSounds");
		createSounds();
		trace("createTextures");
		createTextures();
		trace("createDisplays");
		createDisplays();

		addDisplays();

		window.onRender.add(_ -> brilliantInit(window), true, 9000);

		window.onResize.add(resize);
		window.onKeyDown.add(controlVolume);
		window.onClose.add(Chart.destroy);

		#if FV_DEBUG
		DeveloperStuff.init(window, this);
		#end

		window.onMouseDown.add((x, y, button) -> {
			try {
				if (mouseDown != null)
					mouseDown(x, y, button);
			} catch (e:Dynamic) {
				logCrash('onMouseDown', e);
			}
		});

		var title = Application.current.window.title;
		var titleLen = title.length;
		Application.current.window.title = title.substring(0, titleLen - 13);
	}

	function brilliantInit(window:Window) {
		var frameRate = SaveData.state.graphics.frameRate;
		var vsync = SaveData.state.graphics.vsync;
		FunkinMainLoop.run(frameRate, false, vsync);

		trace("1");
		conductor = new Conductor();

		trace("2");
		OptionsMenu.init(topDisplay);
		optionsMenu = new OptionsMenu();

		trace("3");
		FreeplayMenu.init(topDisplay);
		freeplayMenu = new FreeplayMenu();

		trace("4");
		StoryMenu.init(topDisplay);
		storyMenu = new StoryMenu();

		trace("4.a");
		EditorMenu.preInit(middleDisplay);

		trace("4.b");
		NoteskinEditor.preInit(middleDisplay, bottomDisplay);

		trace("5");
		switchState(MAIN_MENU);

		trace("6");
		resize(peoteView.width, peoteView.height);

		var testSong = Sys.getEnv("FOPV_TEST_SONG");
		if (testSong != null && testSong != "") {
			songChosen = testSong;
			if (Sys.getEnv("FOPV_TEST_EDITOR") != null)
				PlayField.editorModeNext = true;
			switchState(GAMEPLAY);
		}

		_started = true;
	}

	function stateCreate(newState:StateSelection):MenuInput {
		switch (newState) {
			case MAIN_MENU:
				Sys.println('create the main menu');
				mainMenu = new MainMenu();
				mainMenu.init(topDisplay, middleDisplay, bottomDisplay);
				return mainMenu;
			case GAMEPLAY:
				Sys.println('create the gameplay menu');
				playField = new PlayField(songChosen);
				playField.init(topDisplay, middleDisplay, bottomDisplay);
				playField.downScroll = SaveData.state.preferences.downScroll;
				return null;
			case AWARDS:
				return null;
			case NOTE_VIEW:
				Sys.println('create the noteskin editor menu');
				noteskinEditor = new NoteskinEditor();
				noteskinEditor.init(topDisplay, middleDisplay, bottomDisplay);
				return null;
			case EDITOR_MENU:
				Sys.println('create the editor menu');
				editorMenu = new EditorMenu();
				editorMenu.init(topDisplay, middleDisplay, bottomDisplay);
				return editorMenu;
			case NONE:
				return null;
		}
		return null;
	}

	function stateDestroy(oldState:StateSelection) {
		switch (oldState) {
			case MAIN_MENU:
				Sys.println('dispose the main menu');
				mainMenu.dispose();
				mainMenu = null;
			case GAMEPLAY:
				Sys.println('dispose the gameplay menu');
				playField.dispose();
				playField = null;
			case AWARDS:
			case NOTE_VIEW:
				Sys.println('dispose the noteskin editor menu');
				noteskinEditor.dispose();
				noteskinEditor = null;
			case EDITOR_MENU:
				Sys.println('dispose the editor menu');
				editorMenu.dispose();
				editorMenu = null;
			case NONE:
		}
	}

	private function createSounds() {
		sound_scrollIdx = MiniAudio.loadSoundEffect(Paths.asset("assets/sounds/scrollMenu.ogg"));
		sound_confIdx = MiniAudio.loadSoundEffect(Paths.asset("assets/sounds/confirmMenu.ogg"));
		sound_cancelIdx = MiniAudio.loadSoundEffect(Paths.asset("assets/sounds/cancelMenu.ogg"));
		sound_hitsIdx = MiniAudio.loadSoundEffect(Paths.asset("assets/sounds/hitsound.wav"));
	}

	public function playScrollSound() {
		MiniAudio.playSoundEffect(sound_scrollIdx, 0.7);
	}

	public function playConfirmSound() {
		MiniAudio.playSoundEffect(sound_confIdx, 0.7);
	}

	public function playCancelSound() {
		MiniAudio.playSoundEffect(sound_cancelIdx, 0.7);
	}

	public function playHitsound() {
		MiniAudio.playSoundEffect(sound_hitsIdx, 0.7);
	}

	private function createTextures() {
		var stamp = haxe.Timer.stamp();
		Sys.println("Preloading textures...");

		Tools.getIconGridMap('assets/images/ui');

		HealthBarSprite.healthBarProperties = Tools.parseHealthBarConfig('assets/images/ui');
		UISprite.timeBarProperties = Tools.parseTimeBarConfig('assets/images/ui');
		NoteskinManager.init();

		TextureSystem.createTexture("mainMenuBGTex", "assets/images/mainMenu/menuBG.png", false, true, true);
		TextureSystem.createTexture("mainMenuSheet", "assets/images/mainMenu/sheet.png", false, true, true);
		TextureSystem.createTexture("uiTex", "assets/images/ui/uiSheet.png", false, true, true);
		TextureSystem.createTexture("hbTex", "assets/images/ui/hbSheet.png", false, true, true);
		TextureSystem.createTexture("storyModeSheet", "assets/images/ui/storyModeSheet.png", false, true, true);
		TextureSystem.createTexture("alphabetSheet", "assets/alphabetText/sheet.png", false, true, true);

		Sys.println('Done! Took ${(haxe.Timer.stamp() - stamp) * 1000}ms');
	}

	private function createDisplays() {
		var stamp = haxe.Timer.stamp();
		Sys.println("Creating displays...");
		bottomDisplay = new CustomDisplay(0, 0, window.width, window.height, 0x11111100);
		middleDisplay = new CustomDisplay(0, 0, window.width, window.height, 0x00000000);
		topDisplay = new CustomDisplay(0, 0, window.width, window.height, 0x00000000);
		Sys.println('Done! Took ${(haxe.Timer.stamp() - stamp) * 1000}ms');
	}

	private function addDisplays() {
		var stamp = haxe.Timer.stamp();
		Sys.println("Adding displays...");

		peoteView.addDisplay(bottomDisplay);
		peoteView.addDisplay(middleDisplay);
		peoteView.addDisplay(topDisplay);
		Sys.println('Done! Took ${(haxe.Timer.stamp() - stamp) * 1000}ms');
	}

	private function controlVolume(keyCode:KeyCode, keyModifier:KeyModifier) {
		switch (keyCode) {
			case KeyCode.EQUALS:
				Mixer.globalVolume = Math.min(Mixer.globalVolume + 0.1, 1);
				Sys.println('NEW VOLUME: ${Mixer.globalVolume}');
			case KeyCode.MINUS:
				Mixer.globalVolume = Math.max(Mixer.globalVolume - 0.1, 0);
				Sys.println('NEW VOLUME: ${Mixer.globalVolume}');
			default:
		}
	}

	var newDeltaTime:Float = 0;
	var simulatedDeltaTime:Float = Math.POSITIVE_INFINITY;
	var startSimulatedDeltaTime:Float = 0;
	var averageFrames:Float = 0;

	override function update(deltaTime:Float) {
		Tools.profileFrame();

		averageFrames++;

		MiniAudio.pumpDeviceRecovery();

		if (startSimulatedDeltaTime == Math.POSITIVE_INFINITY) {
			startSimulatedDeltaTime = haxe.Timer.stamp();
		}

		simulatedDeltaTime = haxe.Timer.stamp();

		if (stateMachine != null && stateMachine.beginFrame()) {
			TextureSystem.processQueue();
		}

		if (_started) {
			try {
				newDeltaTime = 1000.0 / Application.current.window.frameRate;

				if (mainMenu != null && !mainMenu.disposed) {
					mainMenu.update(newDeltaTime);
				}

				if (playField != null && !playField.disposed) {
					if (playField.pauseScreen != null) {
						var pauseScreen = playField.pauseScreen;
						if (!pauseScreen.disposed)
							pauseScreen.update(newDeltaTime);
					}

					if (!playField.paused && !RenderingMode.enabled) {
						playField.update(newDeltaTime);
					}
				}

				if (noteskinEditor != null && !noteskinEditor.disposed) {
					noteskinEditor.update(newDeltaTime);
				}

				if (editorMenu != null && !editorMenu.disposed) {
					editorMenu.update(newDeltaTime);
				}

				if (optionsMenu.active) {
					optionsMenu.update(newDeltaTime);
				}

				if (storyMenu.active) {
					storyMenu.update(newDeltaTime);
				}
			} catch (e:Dynamic) {
				logCrash('update', e);
			}
		}

		var delta = simulatedDeltaTime - startSimulatedDeltaTime;
		if (delta >= 1) {
			startSimulatedDeltaTime = haxe.Timer.stamp();
			averageFrames = 0;
		}
	}

	override function render(context:RenderContext) {
		super.render(context);

		var renderFrameRate = Application.current.window.frameRate;
		var renderRate = 1000 / renderFrameRate;

		try {
			if (playField != null && !playField.disposed) {
				if (!playField.paused) {
					playField.render();
				}
			}
			if (freeplayMenu != null) {
				if (freeplayMenu.active && currentState != GAMEPLAY) {
					freeplayMenu.render(renderRate);
				}
			}
		} catch (e:Dynamic) {
			logCrash('render', e);
		}

		simulatedDeltaTime = haxe.Timer.stamp() - simulatedDeltaTime;
	}

	function resize(w:Int, h:Int) {
		peoteView.resize(w, h);

		centerDisplayOnWindow(bottomDisplay, w, h);
		centerDisplayOnWindow(middleDisplay, w, h);
		centerDisplayOnWindow(topDisplay, w, h);
	}

	function centerDisplayOnWindow(display:CustomDisplay, w:Int, h:Int) {
		var scale = h / INITIAL_HEIGHT;

		display.width = w;
		display.height = h;
		display.scale = scale;
	}

}