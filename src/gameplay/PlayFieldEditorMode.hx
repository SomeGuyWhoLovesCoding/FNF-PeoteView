package gameplay;

import lime.ui.KeyCode;
import lime.ui.KeyModifier;
import lime.app.Application;
import underlying.miniaudio.MiniAudio;
import haxe.Int64;







@:publicFields
class PlayFieldEditorMode {
	var field:PlayField;

	var snapMultiplier:Float = 1.0;

	var snapMs(get, never):Float;

	inline function get_snapMs():Float {
		var bpm = Main.conductor != null ? Main.conductor.bpm : 100.0;
		if (bpm <= 0)
			bpm = 100.0;
		return (60000 / bpm / 4) * snapMultiplier;
	}

	var notetype:Int = 1;

	var strumlineInput:StrumlineNoteInteraction;

	var exitPopup:EditorExitPopup;

	var instructionsPopup:EditorInstructionsPopup;
	var headerEditor:HeaderEditorPanel;

	var jackMode:Bool = false;
	var jackDensity:Int128 = Int128.ofInt(8);
	var jackDurationMs:Float = 0;
	var jHeld:Bool = false;
	var jackDensityArmed:Bool = false;
	var jackDurationArmed:Bool = false;
	var jackMultiplyArmed:Bool = false;
	var reloadScheduled:Bool = false;

	function anyPopupOpen():Bool {
		return (exitPopup != null && exitPopup.opened) || (instructionsPopup != null && instructionsPopup.opened) || (headerEditor != null && headerEditor.opened);
	}

	var dirtyChart:Bool = false;

	static inline var AUTOSAVE_INTERVAL_SECONDS:Float = 10.0;
	var autosaveLastStamp:Float = 0.0;

	var playing:Bool = false;


	var edits:EditorEditSystem;


	var gridAlpha:Float = 0.15;


	var smoothPosition:Float = 0;

	static inline var SMOOTH_RATIO:Float = 0.55;

	static inline var SMOOTH_SNAP_MS:Float = 4.0;


	var playbackRate:Float = 1.0;

	static var RATES:Array<Float> = [0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 2.5, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0];


	var keybindPlaceMode:Bool = false;

	var keysActive:Bool = false;

	function new(field:PlayField) {
		this.field = field;
	}


	function build() {
		field.songPosition = 0;
		smoothPosition = 0;
		playbackRate = Mixer.speed;

		if (field.hud != null) {
			field.hud.alphaLerp = 1;
			field.hud.setHUDAlpha(1);
			field.hud.render();
			field.hud.update(Math.POSITIVE_INFINITY);
			field.hud.updateBuffers();
		}

		for (strumline in field.noteSystem.strumlines)
			strumline.playable = false;

		edits = new EditorEditSystem(this);
		strumlineInput = new StrumlineNoteInteraction(field);
		strumlineInput.chartPath = field.chartPathForEditor();
		strumlineInput.attach();
		attachKeys();
		#if cpp
		var testSeek = Sys.getEnv("FOPV_TEST_SEEK");
		if (testSeek != null && testSeek != "") {
			var testPos = Std.parseFloat(testSeek);
			field.songPosition = testPos;
			smoothPosition = testPos;
			if (field.noteSystem != null)
				field.noteSystem.onSongPositionJump(testPos);
		}
		if (Sys.getEnv("FOPV_TEST_SELECTALL") == "1" && edits != null)
			edits.selectAll();
		#end
		exitPopup = new EditorExitPopup(this);
		instructionsPopup = new EditorInstructionsPopup(this);
		headerEditor = new HeaderEditorPanel(this);
	}


	function attachKeys() {
		if (field.disposed || keysActive)
			return;
		keysActive = true;
		#if !android
		Application.current.window.onKeyDown.add(keyDown);
		Application.current.window.onKeyUp.add(keyUp);
		#end
	}

	function detachKeys() {
		if (!keysActive)
			return;
		keysActive = false;
		#if !android
		Application.current.window.onKeyDown.remove(keyDown);
		Application.current.window.onKeyUp.remove(keyUp);
		#end
	}

	function keyUp(code:KeyCode, mod:KeyModifier) {
		if (code == KeyCode.J)
			jHeld = false;
	}

	function keyDown(code:KeyCode, mod:KeyModifier) {
		if (field.disposed)
			return;
		if (code == KeyCode.J)
			jHeld = true;

		if (headerEditor != null && headerEditor.opened) {
			headerEditor.handleKey(code, mod);
			return;
		}
		if (exitPopup != null && exitPopup.opened) {
			exitPopup.handleKey(code, mod);
			return;
		}
		if (instructionsPopup != null && instructionsPopup.opened) {
			instructionsPopup.handleKey(code, mod);
			return;
		}

		if (code == KeyCode.F1) {
			if (instructionsPopup != null)
				instructionsPopup.open();
			return;
		}
		if (code == KeyCode.F3) {
			if (headerEditor != null)
				headerEditor.open();
			return;
		}
		if (code == KeyCode.F4) {
			toggleJackMode();
			return;
		}
		if (code == KeyCode.F5) {
			toggleChartFormat();
			return;
		}

		if ((code == SaveData.state.controls.ui.back || code == KeyCode.ESCAPE) && edits != null && edits.hasSelection()) {
			edits.clearSelection();
			updateReadout();
			return;
		}

		if (code == SaveData.state.controls.ui.back || code == KeyCode.ESCAPE) {
			if (exitPopup != null) {
				exitPopup.open();
				return;
			}
			if (field.paused)
				field.resume();
			else
				field.pause(false);
			return;
		}

		if (code == SaveData.state.controls.game.pause) {
			togglePlayback();
			return;
		}

		if (field.paused)
			return;

		if (code == KeyCode.J && jackMode) {
			final ctrl = (mod & KeyModifier.CTRL) != 0;
			final shift = (mod & KeyModifier.SHIFT) != 0;
			if (ctrl && shift) {
				jackMultiplyArmed = true;
				return;
			}
			if (ctrl) {
				jackDensityArmed = true;
				return;
			}
			if (shift) {
				jackDurationArmed = true;
				return;
			}
		}
		if (jackMode && (code == KeyCode.UP || code == KeyCode.DOWN)) {
			final dir = code == KeyCode.UP ? 1 : -1;
			final ctrl = (mod & KeyModifier.CTRL) != 0;
			final shift = (mod & KeyModifier.SHIFT) != 0;
			if (jackMultiplyArmed || (jHeld && ctrl && shift)) {
				jackMultiplyArmed = false;
				multiplyJackDensity(dir > 0);
				return;
			}
			if (jackDensityArmed || (jHeld && ctrl)) {
				jackDensityArmed = false;
				adjustJackDensity(dir);
				return;
			}
			if (jackDurationArmed || (jHeld && shift)) {
				jackDurationArmed = false;
				adjustJackDuration(dir);
				return;
			}
		}

		if ((mod & KeyModifier.CTRL) != 0) {
			switch (code) {
				case KeyCode.Z:
					if (edits != null)
						edits.undo();
					return;
				case KeyCode.Y:
					if (edits != null)
						edits.redo();
					return;
				case KeyCode.A:
					if (edits != null) {
						edits.selectAll();
						updateReadout();
					}
					return;
				case KeyCode.C:
					if (edits != null && edits.copy())
						Main.current.playScrollSound();
					return;
				case KeyCode.X:
					if (edits != null) {
						edits.cut();
						updateReadout();
					}
					return;
				case KeyCode.V:
					if (edits != null) {
						edits.paste();
						updateReadout();
					}
					return;
				case KeyCode.UP:
					cyclePlaybackRate(1);
					return;
				case KeyCode.DOWN:
					cyclePlaybackRate(-1);
					return;
				default:
			}
		}

		if (code == KeyCode.F2) {
			keybindPlaceMode = !keybindPlaceMode;
			Main.current.playScrollSound();
			updateReadout();
			return;
		}

		if (keybindPlaceMode) {
			var lane = laneForBind(code);
			if (lane >= 0) {
				var remove = false;
				if (strumlineInput != null)
					remove = strumlineInput.findNoteAt(lane, 1, strumlineInput.snapTime(field.songPosition)) >= 0;
				placeAtPlayhead(lane, remove);
				return;
			}
		}

		if ((mod & KeyModifier.SHIFT) != 0) {
			switch (code) {
				case KeyCode.UP:
					if (strumlineInput != null)
						strumlineInput.nudgeHoldDuration(1);
					return;
				case KeyCode.DOWN:
					if (strumlineInput != null)
						strumlineInput.nudgeHoldDuration(-1);
					return;
				default:
			}
		}

		if ((mod & KeyModifier.ALT) != 0 && (code == KeyCode.LEFT || code == KeyCode.RIGHT)) {
			var dir = code == KeyCode.RIGHT ? 1 : -1;
			var dIndex = 0, dLane = 0;
			if ((mod & KeyModifier.CTRL) != 0)
				dLane = dir;
			else
				dIndex = dir;
			if (edits != null && edits.hasSelection()) {
				if (edits.shiftSelection(dIndex, dLane))
					updateReadout();
			}
			return;
		}

		switch (code) {
			case KeyCode.LEFT:
				seekGridLines(-1, seekLineCount(mod));
			case KeyCode.RIGHT:
				seekGridLines(1, seekLineCount(mod));
			case KeyCode.UP:
				notetype = notetype >= 255 ? 0 : notetype + 1;
				if (strumlineInput != null)
					notetype = strumlineInput.retypeHeldNote(notetype);
				updateReadout();
			case KeyCode.DOWN:
				notetype = notetype <= 0 ? 255 : notetype - 1;
				if (strumlineInput != null)
					notetype = strumlineInput.retypeHeldNote(notetype);
				updateReadout();
			case KeyCode.MINUS:
				field.latencyCompensation -= 10;
				field.updateNoteLatency();
				updateReadout();
			case KeyCode.EQUALS:
				field.latencyCompensation += 10;
				field.updateNoteLatency();
				updateReadout();
			case KeyCode.LEFT_BRACKET:
				snapMultiplier = Math.max(snapMultiplier / 2, 0.03125);
			case KeyCode.RIGHT_BRACKET:
				snapMultiplier = Math.min(snapMultiplier * 2, 64);
			case KeyCode.DELETE, KeyCode.BACKSPACE:
				if (edits != null)
					edits.deleteSelection();
			case KeyCode.M:
				if ((mod & KeyModifier.ALT) != 0 && edits != null) {
					if (edits.mirrorSelection())
						updateReadout();
				}
			case KeyCode.S:
				if ((mod & KeyModifier.CTRL) != 0)
					saveChartToDisk();
			default:
		}
	}

	function seekLineCount(mod:KeyModifier):Int {
		if ((mod & KeyModifier.CTRL) == 0)
			return 1;
		var lines = Std.int(Math.round(4000 / snapMs));
		return lines < 1 ? 1 : lines;
	}

	function seekGridLines(dir:Int, lines:Int) {
		var step = snapMs;
		if (step <= 0)
			step = 1;
		var pos = field.songPosition;
		var target = dir > 0
			? (Math.floor(pos / step) + lines) * step
			: (Math.ceil(pos / step) - lines) * step;
		seekTo(target);
	}


	function laneForBind(code:KeyCode):Int {
		var keybindArray = SaveData.state.controls.game.keybindArray;
		var mania = Chart.header.mania;
		if (keybindArray == null || mania < 1 || mania > keybindArray.length)
			return -1;
		var bind = keybindArray[mania - 1];
		if (bind == null)
			return -1;
		for (i in 0...bind.length) {
			var keybind = bind[i];
			if (keybind == null || keybind.length == 0)
				continue;
			if (code == keybind[0] || (keybind.length > 1 && code == keybind[1]))
				return i;
		}
		return -1;
	}

	function placeAtPlayhead(lane:Int, remove:Bool) {
		if (strumlineInput == null)
			return;

		var timeMs = strumlineInput.snapTime(field.songPosition);
		var noteSystem = field.noteSystem;
		if (noteSystem == null || lane >= noteSystem.strumlines[1].length)
			return;

		if (remove) {
			var id = strumlineInput.findNoteAt(lane, 1, timeMs);
			if (id >= 0 && edits.recordRemoveNote(id)) {
				Main.current.playScrollSound();
				onChartEdited();
			}
			return;
		}

		if (strumlineInput.findNoteAt(lane, 1, timeMs) < 0) {
			var id = edits.recordAddNote(MetaNote.floatToMetaNotePosition(timeMs), 0, lane, notetype, 1);
			if (id >= 0) {
				Main.current.playScrollSound();
				onChartEdited();
			}
		}
	}

	function cyclePlaybackRate(dir:Int) {
		var idx = 0;
		for (i in 0...RATES.length) {
			if (Math.abs(RATES[i] - playbackRate) < 0.001) {
				idx = i;
				break;
			}
		}
		idx += dir;
		if (idx < 0)
			idx = 0;
		if (idx >= RATES.length)
			idx = RATES.length - 1;
		playbackRate = RATES[idx];
		Mixer.speed = playbackRate;
		updateReadout();
	}



	function togglePlayback() {
		if (field.disposed || field.paused || field.songEnded)
			return;

		if (playing) {
			var conductor = Main.conductor;
			conductor.onMeasure.remove(field.measureHit);
			conductor.onStep.remove(field.stepHit);
			conductor.onBeat.remove(field.beatHit);

			field.songPosition = MiniAudio.getPlaybackPosition();
			Mixer.stopMusic();
			field.songStarted = false;
			playing = false;
			smoothPosition = field.songPosition;

			if (field.noteSystem != null)
				field.noteSystem.onSongPositionJump(field.songPosition);
		} else {
			var target = field.songPosition;
			if (target < 0)
				target = 0;
			if (target > Mixer.length - 1000)
				target = Mixer.length - 1000;
			Mixer.setTime(Math.max(target, 0.0), field);
			field.songPosition = Math.max(target, 0.0);

			if (strumlineInput != null)
				strumlineInput.cancelPanFling();

			field.onStartSong.dispatch(Chart.header);
			playing = true;

			field.songPosition = MiniAudio.getPlaybackPosition();
		}
	}




	function seekTo(value:Float) {
		if (field.disposed || field.paused)
			return;
		if (value < 0)
			value = 0;
		if (value > Mixer.length - 1000)
			value = Mixer.length - 1000;

		if (playing) {
			Mixer.setTime(Math.max(value, 0.0), field);
			field.songPosition = value;
			if (field.noteSystem != null) {
				var pos = value;
				field.noteSystem.onSongPositionJump(pos);
			}
			return;
		}

		field.songPosition = value;
	}


	function onChartEdited() {
		dirtyChart = true;

		if (field.noteSystem != null)
			field.noteSystem.onChartMutated(smoothPosition);
	}


	function saveChartToDisk(silent:Bool = false) {
		if (File.saveChart()) {
			dirtyChart = false;
			if (!silent)
				Main.current.playHitsound();
		}
	}


	function tickAutosave() {
		var now = haxe.Timer.stamp();
		if (autosaveLastStamp == 0.0) {
			autosaveLastStamp = now;
			return;
		}
		if (now - autosaveLastStamp < AUTOSAVE_INTERVAL_SECONDS)
			return;
		if (!dirtyChart) {
			autosaveLastStamp = now;
			return;
		}
		if (playing)
			return;
		if (strumlineInput != null) {
			if (strumlineInput.isDown || strumlineInput.holdEditing)
				return;
			if (strumlineInput.panning || Math.abs(strumlineInput.panFlingMs) >= 0.5)
				return;
		}
		if (Math.abs(smoothPosition - field.songPosition) > SMOOTH_SNAP_MS)
			return;
		autosaveLastStamp = now;
		saveChartToDisk(true);
	}


	function advanceSmoothScroll(deltaTime:Float):Float {
		if (playing) {
			smoothPosition = field.songPosition;
			return smoothPosition;
		}

		var target = field.songPosition;
		if (Math.abs(target - smoothPosition) <= SMOOTH_SNAP_MS) {
			smoothPosition = target;
			return smoothPosition;
		}

		var ratio = 1 - Math.pow(1 - SMOOTH_RATIO, Math.max(deltaTime, 0) / (1000 / 60));
		smoothPosition = Tools.lerp(smoothPosition, target, ratio);
		return smoothPosition;
	}


	static inline function int128Cmp(a:Int128, b:Int128):Int {
		return Int64.compare(Int128.compare(a, b), Int64.ofInt(0));
	}

	function toggleJackMode() {
		jackMode = !jackMode;
		jHeld = false;
		jackDensityArmed = false;
		jackDurationArmed = false;
		jackMultiplyArmed = false;
		if (jackMode && jackDurationMs <= 0) {
			final step = snapMs > 0 ? snapMs : 1.0;
			jackDurationMs = step * 4;
		}
		Main.current.playScrollSound();
		updateReadout();
	}

	function adjustJackDensity(dir:Int) {
		final one = Int128.ofInt(1);
		final maxCount = Int128.make(Int64.ofInt(0), Int64.ofInt(-1));
		jackDensity = Int128.add(jackDensity, Int128.ofInt(dir));
		if (int128Cmp(jackDensity, one) < 0) jackDensity = one;
		if (int128Cmp(jackDensity, maxCount) > 0) jackDensity = maxCount;
		Main.current.playScrollSound();
		updateReadout();
	}

	function multiplyJackDensity(up:Bool) {
		final one = Int128.ofInt(1);
		final two = Int128.ofInt(2);
		final maxCount = Int128.make(Int64.ofInt(0), Int64.ofInt(-1));
		if (up) {
			final half = Int128.div(maxCount, two);
			if (int128Cmp(jackDensity, half) >= 0) jackDensity = maxCount;
			else jackDensity = Int128.mul(jackDensity, two);
		} else {
			jackDensity = Int128.div(jackDensity, two);
			if (int128Cmp(jackDensity, one) < 0) jackDensity = one;
		}
		Main.current.playScrollSound();
		updateReadout();
	}

	function adjustJackDuration(dir:Int) {
		final step = snapMs > 0 ? snapMs : 1.0;
		jackDurationMs = Math.max(0, jackDurationMs + dir * step);
		Main.current.playScrollSound();
		updateReadout();
	}

	function placeJack(lane:Int, strumlineIdx:Int, startMs:Float):Bool {
		if (edits == null || int128Cmp(jackDensity, Int128.ofInt(1)) < 0)
			return false;
		if (File.getChartFormat() == 0 && int128Cmp(jackDensity, Int128.ofInt(1024)) > 0) {
			if (!File.convertChartFormat(1))
				return false;
			dirtyChart = false;
		}
		final first = MetaNote.floatToMetaNotePosition(startMs);
		final last = MetaNote.floatToMetaNotePosition(startMs + Math.max(0, jackDurationMs));
		final ok = edits.addJack(first, last, 0, Int128.toStr(jackDensity), lane, notetype, strumlineIdx);
		if (ok)
			updateReadout();
		return ok;
	}

	function toggleChartFormat() {
		if (field == null || field.disposed)
			return;
		final target = File.getChartFormat() == 1 ? 0 : 1;
		if (File.convertChartFormat(target)) {
			dirtyChart = false;
			Main.current.playHitsound();
		} else {
			Main.current.playCancelSound();
		}
		updateReadout();
	}

	function reloadEditorSession() {
		if (field == null || field.disposed || reloadScheduled)
			return;
		reloadScheduled = true;
		if (dirtyChart)
			saveChartToDisk(true);
		Tools.forSync(() -> {
			reloadScheduled = false;
			if (field != null && !field.disposed)
				Main.switchState(GAMEPLAY, true);
		});
	}

	function updateReadout() {
		if (field.hud == null)
			return;

		var scoreTxt = HUD.scoreTxt;
		if (scoreTxt == null)
			return;

		var rateStr = playbackRate == Math.floor(playbackRate) ? Std.string(Math.floor(playbackRate)) : Std.string(playbackRate);
		var typeStr = 'type: $notetype';
		var latStr = ' | lat: ${field.latencyCompensation}ms';
		var laneStr = '';
		if (strumlineInput != null && strumlineInput.hoverStrumline >= 0)
			laneStr = ' | lane: ${strumlineInput.hoverStrumline}';
		var selStr = '';
		if (edits != null && edits.hasSelection())
			selStr = ' | sel: ${Int128.toStr(edits.selectionSize())}' ;
		final fmtStr = ' | fmt: ${File.getChartFormat() == 1 ? "tfvc" : "fvc"}';
		final jackStr = jackMode ? ' | JACK: ${Int128.toStr(jackDensity)} notes ${Std.int(jackDurationMs)}ms' : '';
		scoreTxt.text = 'rate: x$rateStr | $typeStr$latStr | kbd: ${keybindPlaceMode ? "ON" : "OFF"}$laneStr$selStr$fmtStr$jackStr';

		var healthBar = field.hud.healthBar;
		scoreTxt.x = healthBar.bg.x + ((healthBar.bg.w - scoreTxt.width) * 0.5);
	}


	function dispose() {
		detachKeys();
		if (exitPopup != null) {
			exitPopup.dispose();
			exitPopup = null;
		}
		if (instructionsPopup != null) {
			instructionsPopup.dispose();
			instructionsPopup = null;
		}
		if (headerEditor != null) {
			headerEditor.dispose();
			headerEditor = null;
		}
		if (strumlineInput != null) {
			strumlineInput.dispose();
			strumlineInput = null;
		}
	}
}
