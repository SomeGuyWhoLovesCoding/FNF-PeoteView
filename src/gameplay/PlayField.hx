package gameplay;

import lime.ui.KeyCode;
import lime.app.Event;




@:publicFields
class PlayField {
	var roof(default, null):CustomDisplay;
	var display(default, null):CustomDisplay;
	var view(default, null):CustomDisplay;

	static var editorModeNext:Bool = false;

	var playfieldEditorMode(default, null):Bool = false;

	var editorMode(default, null):PlayFieldEditorMode;

	var frontend(default, null):PlayFieldFrontEnd;

	var field(get, never):Field;

	inline function get_field():Field {
		return frontend != null ? frontend.field : null;
	}

	var countdownDisp(get, never):CountdownDisplay;

	inline function get_countdownDisp():CountdownDisplay {
		return frontend != null ? frontend.countdownDisp : null;
	}

	#if linc_luajit_funkinview
	var funkinviewlua(get, never):FunkinViewLua;

	inline function get_funkinviewlua():FunkinViewLua {
		return frontend != null ? frontend.funkinviewlua : null;
	}
	#end

	inline function luaCall(fname:String, args:haxe.Rest<Dynamic>) {
		#if linc_luajit_funkinview
		if (frontend != null)
			frontend.luaCall(fname, ...args);
		#end
	}

	inline function luaCallStop(fname:String, args:haxe.Rest<Dynamic>):Bool {
		#if linc_luajit_funkinview
		if (frontend != null)
			return frontend.luaCallStop(fname, ...args);
		#end
		return false;
	}

	inline function luaCallVoid(fname:String) {
		#if linc_luajit_funkinview
		if (frontend != null && frontend.funkinviewlua != null)
			frontend.funkinviewlua.callVoid(fname);
		#end
	}

	inline function luaCallStopVoid(fname:String):Bool {
		#if linc_luajit_funkinview
		if (frontend != null && frontend.funkinviewlua != null)
			return frontend.funkinviewlua.callVoidStop(fname);
		#end
		return false;
	}

	inline function luaCallUpdate(fname:String, value:Float) {
		#if linc_luajit_funkinview
		if (frontend != null && frontend.funkinviewlua != null)
			frontend.funkinviewlua.callUpdate(fname, value);
		#end
	}

	inline function luaCallNote6(fname:String, notePos:Float, index:Int, noteDurMs:Float, type:Int, timing:Float, lane:Int) {
		#if linc_luajit_funkinview
		if (frontend != null && frontend.funkinviewlua != null)
			frontend.funkinviewlua.callNote6(fname, notePos, index, noteDurMs, type, timing, lane);
		#end
	}

	inline function luaCallStopNote6(fname:String, notePos:Float, index:Int, noteDurMs:Float, type:Int, timing:Float, lane:Int):Bool {
		#if linc_luajit_funkinview
		if (frontend != null && frontend.funkinviewlua != null)
			return frontend.funkinviewlua.callNote6Stop(fname, notePos, index, noteDurMs, type, timing, lane);
		#end
		return false;
	}

	inline function luaCallNote5(fname:String, notePos:Float, index:Int, noteDurMs:Float, type:Int, lane:Int) {
		#if linc_luajit_funkinview
		if (frontend != null && frontend.funkinviewlua != null)
			frontend.funkinviewlua.callNote5(fname, notePos, index, noteDurMs, type, lane);
		#end
	}

	inline function luaCallStopNote5(fname:String, notePos:Float, index:Int, noteDurMs:Float, type:Int, lane:Int):Bool {
		#if linc_luajit_funkinview
		if (frontend != null && frontend.funkinviewlua != null)
			return frontend.funkinviewlua.callNote5Stop(fname, notePos, index, noteDurMs, type, lane);
		#end
		return false;
	}

	private var chartPath(default, null):String;

	function chartPathForEditor():String {
		return chartPath;
	}

	function new(path:String) {
		chartPath = Paths.asset(path);

		File.setEditorMode(editorModeNext);
		Chart.load(chartPath);
	}

	function init(roof:CustomDisplay, display:CustomDisplay, view:CustomDisplay) {
		this.roof = roof;
		this.display = display;
		this.view = view;

		create(roof, display, Chart.header.mania);
	}

	function changeBpmAt(time:Float, value:Float, timeNum:Float, timeDen:Float) {
		if (Main.conductor != null)
			Main.conductor.changeBpmAt(time, value, timeNum, timeDen);
	}

	static var onRestartingForBackwardTimeSetting(default, null):Bool = false;
	static var timeForRestartingBackwardTime(default, null):Float = 0;

	var ratingJudgementList:Array<Judgement> = [
		[
			1.0 - 0.67,
			0,
			1,
			400
		],
		[1.0 - 0.34, 1, 0.8, 200],
		[1.0, 2, 0.675, 100],
		[Math.POSITIVE_INFINITY, 3, 0.5, 50]
	];

	var ratingThresholds:Array<Float> = [];
	var ratingIDs:Array<Int> = [];
	var ratingScores:Array<Int> = [];
	var ratingAccDeltas:Array<Int128> = [];
	var ratingRows:Array<Judgement> = null;

	function refreshRatingTables() {
		var rows = ratingJudgementList;
		var count = rows == null ? 0 : rows.length;
		if (rows == ratingRows && count == ratingThresholds.length)
			return;
		ratingRows = rows;
		ratingThresholds.resize(count);
		ratingIDs.resize(count);
		ratingScores.resize(count);
		ratingAccDeltas.resize(count);
		for (i in 0...count) {
			var row = rows[i];
			ratingThresholds[i] = row[0];
			ratingIDs[i] = Std.int(row[1]);
			ratingScores[i] = Std.int(row[3]);
			ratingAccDeltas[i] = Int128.mul(Int128.fromFloat(row[2] * 10000), Int128.ofInt(10000));
		}
	}

	var score:Int128 = 0;
	var misses:Int64 = 0;
	var combo:Int128 = 0;
	var accuracy(default, null):Accuracy = new Accuracy();
	var health:Float = 0.5;
	var healthGain:Array<Float>;
	var healthLoss:Array<Float>;
	var deathCounter:Int;
	var startedCountdown:Bool = false;

	var latencyCompensation:Int;

	var noteTime:Float = 0;
	var noteLatency(default, null):Float = 0;

	function updateNoteLatency() {
		noteLatency = latencyCompensation + Mixer.latency();
	}

	// Live clock for deterministic judgement and player input. During audio
	// playback it reads the audio clock directly instead of the last frame's
	// songPosition.
	function currentJudgeTimeMs():Float {
		var raw = songPosition;
		if (startedCountdown && songStarted && !songEnded && !paused && !RenderingMode.enabled
			&& MiniAudio.getMixerState() == 1) {
			raw = MiniAudio.getPlaybackPosition();
		}
		return startedCountdown ? raw - noteLatency : raw;
	}

	var dispShake:Vec2 = {x: 0, y: 0};
	var viewShake:Vec2 = {x: 0, y: 0};

	var additiveDispShake:Point = {x: 0, y: 0, isSmooth: true};
	var additiveViewShake:Point = {x: 0, y: 0, isSmooth: true};

	var scrollSpeed(default, set):Float = 1.0;

	function set_scrollSpeed(value:Float) {
		if (noteSystem != null)
			noteSystem.setScrollSpeed(scrollSpeed = value);
		return value;
	}

	var downScroll(default, set):Bool;

	function set_downScroll(value:Bool) {
		downScroll = value;
		if (noteSystem != null) {
			var t = startedCountdown ? noteTime : songPosition;
			var pos = t;
			noteSystem.resetStrumlines(false);
			noteSystem.update(pos);
			noteSystem.renderNotes(pos);
		}
		if (hud != null) {
			hud.render();
			hud.update(Math.POSITIVE_INFINITY);
			hud.updateBuffers();
		}
		return value;
	}

	var practiceMode:Bool;
	var songStarted(default, set):Bool;
	var songEnded(default, null):Bool;
	var disposed(default, null):Bool;
	var paused(default, null):Bool;
	var died(default, null):Bool;
	var botplay(default, set):Bool;

	@:allow(gameplay.PlayFieldEditorMode)
	function set_songStarted(value:Bool):Bool {
		return songStarted = value;
	}

	function set_botplay(value:Bool) {
		// Set the mode first so the re-prepare in updateJudgement uses it.
		botplay = value;
		if (noteSystem != null) {
			var nowMs = currentJudgeTimeMs();
			noteSystem.updateJudgement(nowMs);
			noteSystem.resetJudgement(true);
			var t = startedCountdown ? noteTime : songPosition;
			var pos = t;
			noteSystem.resetPlayerStrumlines();
			noteSystem.update(pos);
		}
		return value;
	}

	@:isVar var mania(get, set):Int = 0;

	inline function get_mania() {
		return mania;
	}

	inline function set_mania(value:Int) {
		if (mania > 256)
			mania = 256;
		if (mania < 1)
			mania = 1;

		return mania = value;
	}

	var hud(default, null):HUD;

	var inputSystem(default, null):InputSystem;
	var noteSystem(default, null):NoteSystem;
	var eventSystem(default, null):EventSystem;

	var pauseScreen(default, null):PauseScreen;

	var onStartSong:Event<Header->Void>;
	var onPauseSong:Event<Header->Void>;
	var onResumeSong:Event<Header->Void>;
	var onStopSong:Event<Header->Void>;
	var onDeath:Event<Header->Int->Void>;
	var onNoteHit:Event<MetaNote->Float->Void>;
	var onNoteMiss:Event<MetaNote->Void>;
	var onSustainComplete:Event<MetaNote->Void>;
	var onSustainRelease:Event<MetaNote->Void>;
	var onKeyPress:Event<KeyCode->Void>;
	var onKeyRelease:Event<KeyCode->Void>;

	var flipHealthBar:Bool;
	var hitbox:Float = 220;
	var ready:Bool = false;

	function setTime(value:Float, pushToOffset:Float = 0) {
		if (disposed || songEnded || paused || died)
			return;

		if (playfieldEditorMode) {
			if (!songStarted && (editorMode == null || !editorMode.playing))
				return;
			if (value < 0)
				value = 0;
			if (value > Mixer.length - 1000)
				value = Mixer.length - 1000;
			Mixer.setTime(Math.max(value, 0.0), this);
			songPosition = value;
			if (noteSystem != null) {
				var pos = value;
				noteSystem.onSongPositionJump(pos, pushToOffset);
			}
			return;
		}

		if (!songStarted)
			return;
		if (value > Mixer.length - 1000)
			value = Mixer.length - 1000;

		var isBackwards = value < songPosition;

		if (isBackwards) {
			onRestartingForBackwardTimeSetting = true;
			timeForRestartingBackwardTime = value;

			if (eventSystem != null)
				eventSystem.clearEventTimers();

			luaCall('preTimeChange', timeForRestartingBackwardTime, Chart.header);

			pause(false);
			Tools.forSync(() -> {
				Main.switchState(GAMEPLAY, true);
			});
		}

		Mixer.setTime(Math.max(value, 0.0), this);

		if (isBackwards)
			return;

		if (hud != null && SaveData.state.preferences.ratingPopup)
			hud.hideRatingPopup();

		if (noteSystem != null) {
			var pos = value;
			noteSystem.onSongPositionJump(pos, pushToOffset);
		}

		if (field != null)
			field.resetCharacters();
	}

	var songPosition:Float;

	function create(roof:CustomDisplay, display:CustomDisplay, initialMania:Int = 4) {
		mania = initialMania;
		playfieldEditorMode = editorModeNext;

		healthLoss = [for (i in 0...128) 0.02];
		healthGain = [for (i in 0...128) 0.025];

		onStartSong = new Event<Header->Void>();
		onPauseSong = new Event<Header->Void>();
		onResumeSong = new Event<Header->Void>();
		onStopSong = new Event<Header->Void>();
		onDeath = new Event<Header->Int->Void>();

		onNoteHit = new Event<MetaNote->Float->Void>();
		onNoteMiss = new Event<MetaNote->Void>();
		onSustainComplete = new Event<MetaNote->Void>();
		onSustainRelease = new Event<MetaNote->Void>();
		onKeyPress = new Event<KeyCode->Void>();
		onKeyRelease = new Event<KeyCode->Void>();

		var timeSig = Chart.header.timeSig;

		onStartSong.add(startSong);
		onStopSong.add(stopSong);
		onDeath.add(gameOver);

		// Reset the tempo map before sizing the countdown. Leftover BPM changes
		// from the editor or a previous song must not change the header crochet.
		var conductor = Main.conductor;
		conductor.offset = 0;
		conductor.resetToBase(Chart.header.bpm, timeSig[0], timeSig[1]);
		songPosition = -conductor.crochet * 4.5;

		HUD.init();
		if (!SaveData.state.preferences.hideHUD)
			hud = new HUD(display, this);

		if (!playfieldEditorMode)
			inputSystem = new InputSystem(initialMania, this);

		NoteSystem.init();
		noteSystem = new NoteSystem(this);

		Mixer.init(Chart.header);

		eventSystem = new EventSystem(this);

		if (!playfieldEditorMode) {
			PauseScreen.init(roof);
			pauseScreen = new PauseScreen(Chart.header.difficulty);
		}

		scrollSpeed = Chart.header.speed;

		if (playfieldEditorMode) {
			editorMode = new PlayFieldEditorMode(this);
			editorMode.build();
			startedCountdown = false;

			attachDebugKey();
			return;
		}

		frontend = new PlayFieldFrontEnd(this);
		frontend.build(chartPath);

		attachDebugKey();

		countdownDisp.conductor.onBeatUnoffsetted.add(countdownBeatHit);

		if (RenderingMode.enabled) {
			RenderingMode.initRender();
		}

		startedCountdown = !onRestartingForBackwardTimeSetting;

		if (luaCallStop('startCountdown', formatCustomSongName(Chart.header.title), Chart.header.difficulty))
			startedCountdown = true;
		luaCallVoid('createPost');

		if (onRestartingForBackwardTimeSetting) {
			onRestartingForBackwardTimeSetting = false;
			startSong(Chart.header);
			setTime(timeForRestartingBackwardTime);

			songPosition = timeForRestartingBackwardTime;

			startedCountdown = true;

			luaCall('postTimeChange', timeForRestartingBackwardTime, Chart.header);

			timeForRestartingBackwardTime = 0;
		}
	}

	function resetHUD() {
		if (hud != null) {
			hud.dispose();
			hud = null;
		}

		if (!SaveData.state.preferences.hideHUD) {
			hud = new HUD(display, this);
			hud.alphaLerp = 1;
			hud.setHUDAlpha(1);
			hud.render();
			hud.update(Math.POSITIVE_INFINITY);
			hud.updateBuffers();
		}
	}

	/** Re-reads eventList.json and re-applies conductor events at the editor playhead. **/
	function reloadEventSystem() {
		eventSystem = new EventSystem(this);
		if (eventSystem != null && editorMode != null)
			eventSystem.resetConductorAt(editorMode.smoothPosition);
	}

	function scanForEventFile(e:EventSystem) {
		var eventsPath = '$chartPath/eventList.json';
		if (!sys.FileSystem.exists(eventsPath)) {
			Sys.println("  [ Event System ] No event json file, but go on anyway.");
			return false;
		}
		Sys.println("  [ Event System ] Event json file found, parsing...");

		var content = sys.io.File.getContent(eventsPath);
		var rawJsonParent = haxe.Json.parse(content);

		var rawJson:Array<EventSystem.RawEventObject> = rawJsonParent.events;

		for (event in rawJson) {
			e.parsedObjects.push(new EventSystem.EventObject(event.evName, event.value1, event.value2 != null ? event.value2 : "", event.evTime));
		}

		e.init();

		return true;
	}

	var eventTimers:Array<EventTimer> = [];

	function update(deltaTime:Float) {
		if (disposed || paused)
			return;

		#if linc_luajit_funkinview
		if (funkinviewlua != null)
			funkinviewlua.updateVariablesList();
		#end
		luaCallUpdate('update', deltaTime);

		if (!ready) {
			ready = true;
			return;
		}

		display.update();
		view.update();

		additiveDispShake.x = 0;
		additiveDispShake.y = 0;
		additiveViewShake.x = 0;
		additiveViewShake.y = 0;

		if (playfieldEditorMode) {
			Mixer.update(this, deltaTime);
			updateNoteLatency();
			noteTime = songPosition - noteLatency;
			Main.conductor.time = noteTime;

			if (hud != null)
				hud.update(deltaTime);

			var renderPos = editorMode != null ? editorMode.advanceSmoothScroll(deltaTime) : songPosition;
			if (eventSystem != null)
				eventSystem.update(deltaTime, renderPos);
			var pos = renderPos;
			if (noteSystem != null)
				noteSystem.update(pos);

			if (editorMode != null)
				editorMode.updateReadout();

			if (editorMode != null)
				editorMode.tickAutosave();

			if (editorMode != null && editorMode.strumlineInput != null)
				editorMode.strumlineInput.update(deltaTime);

			if (editorMode != null && editorMode.exitPopup != null)
				editorMode.exitPopup.update(deltaTime);

			if (editorMode != null && editorMode.instructionsPopup != null)
				editorMode.instructionsPopup.update(deltaTime);

			if (editorMode != null && editorMode.headerPopup != null)
				editorMode.headerPopup.update(deltaTime);

			if (editorMode != null && editorMode.eventPopup != null)
				editorMode.eventPopup.update(deltaTime);
			return;
		}

		if (frontend != null)
			frontend.update(deltaTime);

		var ratio = Math.max(Math.min((deltaTime * 0.01), 1), 0);
		if (display.fov != 1)
			display.fov = Tools.lerp(display.fov, 1, ratio);
		if (view.fov != 1)
			view.fov = Tools.lerp(view.fov, 1, ratio);

		if (eventSystem != null && !died) {
			eventSystem.update(deltaTime, songPosition);
		}

		display.shake(dispShake.x + additiveDispShake.x, dispShake.y + additiveDispShake.y);
		if (frontend != null)
			frontend.updateCamera(deltaTime);

		if (!died) {
			if (startedCountdown) {
				Mixer.update(this, deltaTime);

				updateNoteLatency();
				noteTime = songPosition - noteLatency;

				if (!songStarted && !songEnded) {
					if (countdownDisp != null && countdownDisp.conductor != null) {
						countdownDisp.conductor.time = songPosition;
					}
				}
			}

			var renderingModeEnabled = RenderingMode.enabled;
			if (hud != null)
				hud.update(renderingModeEnabled ? (1000 / RenderingMode.frameRate) : deltaTime);

			var t = startedCountdown ? noteTime : songPosition;

			Main.conductor.time = t;

			var pos = t;

			if (noteSystem != null) {
				noteSystem.update(pos);
			}

			luaCallUpdate('updatePost', deltaTime);
			luaCallUpdate('postUpdate', deltaTime);

			return;
		}

		disposeNoteSystemAndHUD();
		if (pauseScreen != null) {
			pauseScreen.dispose();
			pauseScreen = null;
		}
	}

	function render() {
		if (playfieldEditorMode) {
			var noteSystem = noteSystem;
			if (noteSystem != null) {
				var renderPos = editorMode != null ? editorMode.smoothPosition : songPosition;
				noteSystem.renderNotes(renderPos);
			}
			if (hud != null) {
				hud.render();
				hud.updateBuffers();
			}
			return;
		}

		luaCallVoid('render');

		var renderingModeEnabled = RenderingMode.enabled;
		if (renderingModeEnabled)
			update(1000 / RenderingMode.frameRate);
		var noteSystem = noteSystem;
		if (noteSystem != null) {
			var t = startedCountdown ? noteTime : songPosition;
			var pos = t;
			noteSystem.renderNotes(pos);
		}

		var frontend = frontend;
		if (frontend != null) {
			frontend.render();
		}

		var hud = hud;
		if (hud != null) {
			hud.render();


			hud.updateBuffers();
		}

		if (renderingModeEnabled)
			RenderingMode.pipeFrame();

		luaCallVoid('renderPost');
		luaCallVoid('postRender');
	}

	function pause(showpausescreen:Bool = true) {
		if (disposed || paused || died || RenderingMode.enabled)
			return;

		if (luaCallStopVoid('pause'))
			return;

		if (showpausescreen && pauseScreen != null)
			pauseScreen.open();
		if (songStarted)
			Mixer.stopMusic();
		if (noteSystem != null) {
			var pos = songPosition;
			noteSystem.resetStrumlines();
		}
		if (!playfieldEditorMode && inputSystem != null)
			inputSystem.removeEvents();

		paused = true;

		if (showpausescreen)
			Main.current.playScrollSound();

		luaCallVoid('pausePost');
		luaCallVoid('postPause');
	}

	function resume() {
		if (disposed || !paused || died)
			return;

		luaCallVoid('resume');

		if (pauseScreen != null)
			pauseScreen.close();
		if (!RenderingMode.enabled && songStarted && !songEnded)
			Mixer.startMusic();
		if (!playfieldEditorMode && inputSystem != null) {
			Tools.forSync(inputSystem.addEvents);
		}

		paused = false;

		luaCallVoid('resumePost');
		luaCallVoid('postResume');
	}

	function countdownBeatHit(beat:Float) {
		if (beat == 0 && !songStarted) {
			onStartSong.dispatch(Chart.header);

			if (countdownDisp.conductor != null)
				countdownDisp.conductor.onBeatUnoffsetted.remove(countdownBeatHit);
		}

		if (beat < 0) {
			countdownDisp.countdownTick(Math.floor(4 + beat));
		}
	}

	function stepHit(step:Float) {
		luaCallUpdate('stepHit', step);
	}

	function beatHit(beat:Float) {
		luaCallUpdate('beatHit', beat);
	}

	function measureHit(measure:Float) {
		luaCallUpdate('measureHit', measure);

		if (measure >= 0 && !playfieldEditorMode && SaveData.state.preferences.cameraZooming && songStarted) {
			display.fov += 0.025;
			view.fov += 0.011;
		}
	}

	function hitNote(note:MetaNote, timing:Float, _i:Int64, skipFollowers:Int64 = 0) {
		var judgedCount:Int64 = skipFollowers > 0 ? Int64.add(skipFollowers, Int64.ofInt(1)) : Int64.ofInt(1);
		var notePos = MetaNote.metaNotePositionToSongTime(note.position);
		var noteDurMs = note.duration;
		if (luaCallStopNote6('hitNote', notePos, note.index, noteDurMs, note.type, timing, note.lane)) {
			return;
		}

		var lane = noteSystem != null ? NoteSystem.clampLane(note.lane, noteSystem.strumlines.length) : note.lane;

		var index = 1 + lane;
		if (Chart.header.voicesDirs.length > 1)
			index = 1;
		if (index > 0 && index <= Mixer.trackCount)
			Mixer.changeTrackVolume(index, 1);

		var playable = noteSystem != null && noteSystem.strumlines[lane].playable;

		if (!playable) {
			health -= healthLoss[lane];
			if (health < 0.05) {
				health = 0.05;
			}
			return;
		}

		Int128.addInt64InPlace(combo, judgedCount);

		health += healthGain[lane];
		if (health > 1) {
			health = 1;
		}

		var preferences = SaveData.state.preferences;
		var scoreTxt = HUD.scoreTxt;

		if (scoreTxt != null && preferences.scoreTxtBopping) {
			scoreTxt.scale = 1.1;
		}

		var absTiming = Math.abs(timing);

		refreshRatingTables();
		var last = ratingThresholds.length - 1;
		var rating = last;
		if (absTiming < ratingThresholds[last]) {
			var i = 0;
			while (i < last) {
				if (absTiming < ratingThresholds[i]) {
					rating = i;
					break;
				}
				++i;
			}
		} else if (!(absTiming >= ratingThresholds[last])) {
			return;
		}

		var judgementID = ratingIDs[rating];
		if (hud != null && preferences.ratingPopup)
			hud.respondWithRatingID(judgementID);
		playJudgementHitsound(judgementID);
		Int128.addMulInt64InPlace(accuracy.earned, ratingAccDeltas[rating], judgedCount);
		Int128.addScaledInPlace(accuracy.total, 10000, judgedCount);
		Int128.addScaledInPlace(score, ratingScores[rating], judgedCount);
		postHitNote(notePos, note, timing);
	}

	inline function playJudgementHitsound(judgementID:Int) {
		if (SaveData.state.audio.hitsound && judgementID <= 1)
			Main.current.playHitsound();
	}

	function postHitNote(notePos:Float, note:MetaNote, timing:Float) {
		var noteDurMs = note.duration;
		luaCallNote6('hitNotePost', notePos, note.index, noteDurMs, note.type, timing, note.lane);
		luaCallNote6('postHitNote', notePos, note.index, noteDurMs, note.type, timing, note.lane);
	}

	function missNote(note:MetaNote, _i:Int64, judgedCount:Int64 = 1) {
		if (judgedCount < Int64.ofInt(1))
			judgedCount = Int64.ofInt(1);
		var notePos = MetaNote.metaNotePositionToSongTime(note.position);
		var noteDurMs = note.duration;
		if (luaCallStopNote5('missNote', notePos, note.index, noteDurMs, note.type, note.lane)) {
			return;
		}

		if (practiceMode && health < 0.05) {
			health = 0.05;
		}

		var lane = noteSystem != null ? NoteSystem.clampLane(note.lane, noteSystem.strumlines.length) : note.lane;

		var index = 1 + lane;
		if (Chart.header.voicesDirs.length > 1)
			index = 1;
		if (index > 0 && index <= Mixer.trackCount)
			Mixer.changeTrackVolume(index, 0);

		health -= healthLoss[lane];

		Int128.zeroInPlace(combo);
		Int128.addScaledInPlace(score, -50, judgedCount);
		misses += judgedCount;
		Int128.addScaledInPlace(accuracy.total, 10000, judgedCount);

		if (health < 0 && !disposed)
			onDeath.dispatch(Chart.header, lane);

		luaCallNote5('missNotePost', notePos, note.index, noteDurMs, note.type, note.lane);
		luaCallNote5('postMissNote', notePos, note.index, noteDurMs, note.type, note.lane);
	}

	function completeSustain(note:MetaNote, _i:Int64) {
		var notePos = MetaNote.metaNotePositionToSongTime(note.position);
		var noteDurMs = note.duration;
		luaCallNote5('completeSustain', notePos, note.index, noteDurMs, note.type, note.lane);

		var lane = noteSystem != null ? NoteSystem.clampLane(note.lane, noteSystem.strumlines.length) : note.lane;

		if (noteSystem != null && noteSystem.strumlines[lane].confirmed(note.index))
			return;

		var playable = noteSystem != null && noteSystem.strumlines[lane].playable;

		if (!playable) {
			health -= healthLoss[lane];

			if (health < 0.05) {
				health = 0.05;
			}
		} else {
			health += healthGain[lane];

			if (health > 1) {
				health = 1;
			}
		}

		luaCallNote5('completeSustainPost', notePos, note.index, noteDurMs, note.type, note.lane);
		luaCallNote5('postCompleteSustain', notePos, note.index, noteDurMs, note.type, note.lane);
	}

	inline function releaseSustain(note:MetaNote, _i:Int64) {
		var notePos = MetaNote.metaNotePositionToSongTime(note.position);
		var noteDurMs = note.duration;
		luaCallNote5('releaseSustain', notePos, note.index, noteDurMs, note.type, note.lane);

		combo = 0;

		luaCallNote5('releaseSustainPost', notePos, note.index, noteDurMs, note.type, note.lane);
		luaCallNote5('postReleaseSustain', notePos, note.index, noteDurMs, note.type, note.lane);
	}

	var songStartTime:Float = 0.0;

	function startSong(header:Header) {
		luaCall('startSong', formatCustomSongName(header.title), header.difficulty);

		Sys.println('Song activity is on');

		if (!RenderingMode.enabled) {
			Mixer.startMusic();
		}

		songStarted = true;
		songEnded = false;

		var conductor = Main.conductor;
		conductor.onStep.remove(stepHit);
		conductor.onBeat.remove(beatHit);
		conductor.onMeasure.remove(measureHit);
		conductor.onStep.add(stepHit);
		conductor.onBeat.add(beatHit);
		conductor.onMeasure.add(measureHit);

		if (countdownDisp != null) {
			if (countdownDisp.conductor != null)
				countdownDisp.conductor.onBeatUnoffsetted.remove(countdownBeatHit);
		}

		luaCall('startSongPost', formatCustomSongName(header.title), header.difficulty);
		luaCall('postStartSong', formatCustomSongName(header.title), header.difficulty);
	}

	function stopSong(header:Header) {
		luaCall('stopSong', formatCustomSongName(header.title), header.difficulty);

		Sys.println('Song activity is off');

		if (!RenderingMode.enabled) {
			Mixer.stopMusic();
		} else {
			RenderingMode.stopRender();
		}

		songEnded = true;
		songStarted = false;

		Mixer.setTime(0, null);

		luaCall('stopSongPost', formatCustomSongName(header.title), header.difficulty);
		luaCall('postStopSong', formatCustomSongName(header.title), header.difficulty);

		Main.switchState(Main.songExitState);
	}

	function gameOver(header:Header, lane:Int) {
		luaCallVoid('gameOver');

		if (inputSystem != null) {
			inputSystem.removeEvents();
			haxe.Timer.delay(inputSystem.addEvents, 2000);
		}

		onDeath.remove(gameOver);

		died = true;
		songEnded = true;
		songPosition = 0;

		Sys.println("Game Over");

		if (RenderingMode.enabled) {
			RenderingMode.stopRender();
		}

		var conductor = Main.conductor;
		conductor.onMeasure.remove(measureHit);
		conductor.onStep.remove(stepHit);
		conductor.onBeat.remove(beatHit);

		Mixer.stopMusic();

		Mixer.setTime(0, null);

		if (field != null) {
			var char = field.actors[lane + field.numSpectators];
			if (char == null)
				char = field.actors[1 + field.numSpectators];

			field.actorOnGameOver = char;
		}

		Tools.forSync(disposeNoteSystemAndHUD);

		luaCallVoid('gameOverPost');
		luaCallVoid('postGameOverPost');

		deathCounter++;
	}

	function disposeNoteSystemAndHUD() {
		if (disposed)
			return;

		if (noteSystem != null) {
			noteSystem.dispose();
			noteSystem = null;
		}

		if (hud != null) {
			hud.dispose();
			hud = null;
		}
	}

	var customSongName = "";

	inline function formatCustomSongName(title:String) {
		return customSongName == "" ? title : customSongName;
	}

	var customStage = "";

	inline function formatCustomStage(stage:String) {
		return customStage == "" ? stage : customStage;
	}

	inline function setCustomStage(stage:String) {
		luaCall('onChangeStage', stage);
	}


	var debugKeysActive:Bool = false;


	function attachDebugKey() {
		if (debugKeysActive || disposed)
			return;
		debugKeysActive = true;
		#if !android
		lime.app.Application.current.window.onKeyDown.add(debugKeyDown);
		#end
	}

	function detachDebugKey() {
		if (!debugKeysActive)
			return;
		debugKeysActive = false;
		#if !android
		lime.app.Application.current.window.onKeyDown.remove(debugKeyDown);
		#end
	}

	function debugKeyDown(code:lime.ui.KeyCode, mod:lime.ui.KeyModifier) {
		if (disposed)
			return;
		if (editorMode != null && editorMode.anyPopupOpen())
			return;
		if (code != SaveData.state.controls.game.debug)
			return;

		if (paused)
			return;

		toggleEditorMode();
	}

	function toggleEditorMode() {
		#if linc_luajit_funkinview
		if (!playfieldEditorMode) {
			luaCall('toggleEditorMode', formatCustomSongName(Chart.header.title), Chart.header.difficulty, Chart.header.artist);
		}
		#end

		PlayField.editorModeNext = !playfieldEditorMode;
		File.setEditorMode(editorModeNext);
		Sys.println('  [ Developer ] playfieldEditorMode ${editorModeNext ? "ON" : "OFF"} — restarting song.');

		if (!paused)
			pause(false);
		Tools.forSync(() -> {
			Main.switchState(GAMEPLAY, true);
		});
	}

	function dispose() {
		ready = false;
		disposed = true;

		luaCallVoid('dispose');

		detachDebugKey();

		var conductor = Main.conductor;
		conductor.onMeasure.remove(measureHit);
		conductor.onStep.remove(stepHit);
		conductor.onBeat.remove(beatHit);

		if (editorMode != null) {
			editorMode.dispose();
			editorMode = null;
		}

		if (frontend != null) {
			frontend.dispose();
			frontend = null;
		}

		if (inputSystem != null) {
			inputSystem.dispose();
			inputSystem = null;
		}

		if (noteSystem != null) {
			noteSystem.dispose();
			noteSystem = null;
		}

		if (pauseScreen != null) {
			pauseScreen.dispose();
			pauseScreen = null;
		}

		if (hud != null) {
			hud.dispose();
			hud = null;
		}

		onStartSong.remove(startSong);
		onStopSong.remove(stopSong);
		onDeath.remove(gameOver);

		onStartSong = null;
		onPauseSong = null;
		onResumeSong = null;
		onStopSong = null;
		onDeath = null;
		onNoteHit = null;
		onNoteMiss = null;
		onSustainComplete = null;
		onSustainRelease = null;
		onKeyPress = null;
		onKeyRelease = null;

		songEnded = true;

		Chart.destroy();

		if (display.fov != 1) {
			display.fov = 1;
			display.x = 0;
			display.y = 0;
			display.r = 0;
		}
		if (view.fov != 1) {
			view.fov = 1;
			view.x = 0;
			view.y = 0;
			view.r = 0;
		}

		luaCallVoid('disposePost');
		luaCallVoid('postDispose');
	}
}
