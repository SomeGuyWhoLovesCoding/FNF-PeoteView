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

	function anyPopupOpen():Bool {
		return (exitPopup != null && exitPopup.opened) || (instructionsPopup != null && instructionsPopup.opened);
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

	// Spam marker mode: markers are placed, sized, and densified on the grid.
	var spamMarkerMode:Bool = false;

	// Index into SPAM_DENSITIES (2^20 notes/s by default).
	static inline var SPAM_DENSITY_DEFAULT_LEVEL:Int = 18;
	var spamMarkerDensityLevel:Int = SPAM_DENSITY_DEFAULT_LEVEL;

	// Levels run from 2^2 to 2^127 notes/s.
	static var SPAM_DENSITIES:Array<Float> = [for (i in 2...128) Math.pow(2, i)];

	static function formatGroupedNumber(v:Float):String {
		var n = Math.ffloor(v + 0.5);
		if (!(n >= 1.0))
			return "0";
		if (!(n < Math.POSITIVE_INFINITY))
			return "infinity";
		var digits = "";
		if (n < 9007199254740992.0) { // exact integer below 2^53
			while (n >= 1.0) {
				var digit = n - Math.ffloor(n / 10.0) * 10.0;
				digits = String.fromCharCode(48 + Std.int(digit)) + digits;
				n = Math.ffloor(n / 10.0);
			}
		} else {
			// Above 2^53 doubles stop storing every decimal digit. Spam
			// densities are powers of two, so double the decimal digits
			// directly to print 2^127 exactly.
			var e = Math.round(Math.log(n) / 0.6931471805599453);
			if (e >= 0 && Math.pow(2.0, e) == n) {
				var d:Array<Int> = [1]; // least significant digit first
				var k = 0;
				while (k < e) {
					var carry = 0;
					var j = 0;
					while (j < d.length) {
						var x = d[j] * 2 + carry;
						if (x >= 10) {
							d[j] = x - 10;
							carry = 1;
						} else {
							d[j] = x;
							carry = 0;
						}
						j++;
					}
					if (carry != 0)
						d.push(carry);
					k++;
				}
				var q = d.length - 1;
				while (q >= 0) {
					digits += String.fromCharCode(48 + d[q]);
					q--;
				}
			} else {
				return Std.string(n);
			}
		}
		var out = "";
		var count = 0;
		var i = digits.length - 1;
		while (i >= 0) {
			out = digits.charAt(i) + out;
			count++;
			if (count % 3 == 0 && i > 0)
				out = "," + out;
			i--;
		}
		return out;
	}

	function currentSpamDensity():Float {
		var level = spamMarkerDensityLevel;
		if (level < 0)
			level = 0;
		if (level >= SPAM_DENSITIES.length)
			level = SPAM_DENSITIES.length - 1;
		return SPAM_DENSITIES[level];
	}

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
	}


	function attachKeys() {
		if (field.disposed || keysActive)
			return;
		keysActive = true;
		#if !android
		Application.current.window.onKeyDown.add(keyDown);
		#end
	}

	function detachKeys() {
		if (!keysActive)
			return;
		keysActive = false;
		#if !android
		Application.current.window.onKeyDown.remove(keyDown);
		#end
	}

	function keyDown(code:KeyCode, mod:KeyModifier) {
		if (field.disposed)
			return;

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

		if ((code == SaveData.state.controls.ui.back || code == KeyCode.ESCAPE) && edits != null && edits.hasSelection()) {
			edits.clearSelection();
			updateReadout();
			return;
		}

		if ((code == SaveData.state.controls.ui.back || code == KeyCode.ESCAPE) && strumlineInput != null && strumlineInput.hasSelectedMarker()) {
			strumlineInput.clearSelectedMarkers();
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
						if (strumlineInput != null)
							strumlineInput.clearSelectedMarkers();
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
			if (keybindPlaceMode)
				spamMarkerMode = false;
			Main.current.playScrollSound();
			updateReadout();
			return;
		}

		if (code == KeyCode.F3) {
			spamMarkerMode = !spamMarkerMode;
			if (spamMarkerMode)
				keybindPlaceMode = false;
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
				if (strumlineInput != null && strumlineInput.hasSelectedMarker())
					strumlineInput.deleteSelectedMarkers();
				else if (edits != null)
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
		var markerStr = ' | marker: ${spamMarkerMode ? "ON" : "OFF"}';
		if (strumlineInput != null && strumlineInput.markerHolding && strumlineInput.heldMarkerId >= 0) {
			markerStr += ' | marker density: ${formatGroupedNumber(strumlineInput.heldMarkerDensity)}/s'
				+ ' | notes: ${formatGroupedNumber(strumlineInput.heldMarkerCount)}'
				+ ' | dur: ${formatGroupedNumber(strumlineInput.heldMarkerDurationMs)}ms';
		} else if (strumlineInput != null && strumlineInput.hoverMarkerId >= 0) {
			markerStr += ' | marker density: ${formatGroupedNumber(strumlineInput.hoverMarkerDensity)}/s'
				+ ' | notes: ${formatGroupedNumber(strumlineInput.hoverMarkerCount)}'
				+ ' | dur: ${formatGroupedNumber(strumlineInput.hoverMarkerDurationMs)}ms';
		} else if (spamMarkerMode) {
			markerStr += ' | marker density: ${formatGroupedNumber(currentSpamDensity())}/s';
		}
		if (strumlineInput != null && strumlineInput.markerBlocked)
			markerStr += ' | marker blocked';
		if (field.noteSystem != null && field.noteSystem.noteSpawner != null) {
			var spawner = field.noteSystem.noteSpawner;
			scoreTxt.text = 'pos: ${field.songPosition} | rate: x$rateStr | $typeStr$latStr | kbd: ${keybindPlaceMode ? "ON" : "OFF"}$markerStr$laneStr$selStr'
				+ ' | bottomTime: ${spawner.bottomTime} | topTime: ${spawner.topTime}';
		} else {
			scoreTxt.text = 'pos: ${field.songPosition} | rate: x$rateStr | $typeStr$latStr | kbd: ${keybindPlaceMode ? "ON" : "OFF"}$markerStr$laneStr$selStr | bottomTime: - | topTime: -';
		}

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
		if (strumlineInput != null) {
			strumlineInput.dispose();
			strumlineInput = null;
		}
	}
}
