package underlying.rhythm;

import lime.ui.KeyCode;
import underlying.miniaudio.MiniAudio;
import underlying.miniaudio.StdVectorString;
import tooling.Tools;
import lime.ui.Window;
import underlying.data.SaveData;

@:publicFields
class Mixer {
	static var globalVolume(get, set):Float;
	inline static function get_globalVolume():Float {
		return MiniAudio.getMixerMasterVolume();
	}
	inline static function set_globalVolume(value:Float):Float {
		return MiniAudio.setMixerMasterVolume(value);
	}

	static var trackCount:Int;

	/**
		The ENGINE's device/decoder sample rate, queried from the native
		side (48 kHz as compiled). Every ms <-> PCM-frame conversion MUST
		use this — the old hardcoded 44100 while the engine ran at 48000
		scaled every seek to 91.9% of its target, which showed up as the
		editor resume sending the position BACK by an amount that grew the
		further into the song you were.
	**/
	static var sampleRate(get, never):Int;

	static function get_sampleRate():Int {
		#if (cpp || hl)
		var rate = MiniAudio.getSampleRate();
		return rate > 0 ? rate : 48000;
		#else
		return 48000;
		#end
	}

	static var length(default, null):Float;

	static var speed(default, set):Float = 1;

	static function set_speed(value:Float):Float {
		// 0.1..10: the editor's rate ladder runs 0.25x..10x — clamp the
		// shared setter so nothing (Lua, options, the ladder) can ask the
		// pipeline for a rate its buffers cannot feed (see MAX_PITCH_FRAMES).
		speed = Math.min(Math.max(value, 0.1), 10);
		MiniAudio.setPlaybackRate(speed);
		// Apply the performance preference: keep pitch-preserving time-stretch only when enabled.
		#if (cpp || hl)
		MiniAudio.setStretchEnabled(SaveData.state.preferences.timeStretch != false);
		#end
		return speed;
	}

	static function applyTimeStretchPreference() {
		#if (cpp || hl)
		MiniAudio.setStretchEnabled(SaveData.state.preferences.timeStretch != false);
		#end
	}

	static function setTime(value:Float, playfield:PlayField) {
		var pcmFrame = Tools.betterInt64FromFloat(value * (sampleRate / 1000.0));
		MiniAudio.seekToPCMFrame(pcmFrame);
		if (playfield != null) {
			if (playfield.songEnded) playfield.songPosition = MiniAudio.getPlaybackPosition();
		}
		
		// Reset the window system when seeking to prevent stale data
		accumulatedTime = value;
		audioTimeWindow = [];
		windowIndex = 0;
	}

	static var loadedFiles:Array<String>;

	static public function load(files:Array<String>):Void {
		for (i in 0...files.length)
			files[i] = Paths.asset(files[i]);

		loadedFiles = files;
		MiniAudio.loadFiles(files);
		trackCount = files.length;
		length = MiniAudio.getDuration();

		// A fresh pipeline starts every decoder at full volume: forget the
		// applied cache so the next changeTrackVolume always writes.
		appliedTrackVolume = [];
		for (i in 0...trackCount)
			appliedTrackVolume.push(-1.0);

		// The playback rate is GLOBAL mixer state, not per-song: a fresh
		// load must not drop it. loadFiles rebuilds the whole pipeline
		// (loadFiles → destroy → build on the C++ side); the engine-side
		// atomic is no longer reset by that rebuild, and this re-assert
		// puts the current rate on whatever pipeline just came up — so
		// backwards-seek restarts and song-end transitions keep the rate
		// that was dialed in.
		#if (cpp || hl)
		MiniAudio.setPlaybackRate(speed);
		#end

		// Unified channel system: route the inst and voices into the
		// surround buses (BACKGROUND / CENTER, SUB available) and
		// re-assert the saved stereo / Surround Sound 3.1 output mode
		// for the freshly opened device.
		AudioSampleUnified.onSongLoaded(trackCount);
		
		// Initialize window system state
		accumulatedTime = 0;
		audioTimeWindow = [];
		windowIndex = 0;
		
		Sys.println("  [ Audio Pipeline ]   Song initialized. (Length: " + Tools.formatTime(length, true) + ")");

		// Apply the time-stretch performance preference once the audio system is up.
		#if (cpp || hl)
		MiniAudio.setStretchEnabled(SaveData.state.preferences.timeStretch != false);
		#end
	}

	static public function startMusic():Void {
		MiniAudio.start();
		// FIX: Clear the window to prevent stale timestamps from affecting the resume
		audioTimeWindow = [];
		windowIndex = 0;
	}

	static public function stopMusic():Void {
		MiniAudio.stop();
		// FIX: Clear the window to prevent stale timestamps from affecting the next pause
		audioTimeWindow = [];
		windowIndex = 0;
	}

	static public function destroyMusic():Void {
		MiniAudio.destroy();
		while (loadedFiles.pop() != null) {}
		loadedFiles = null; // Clean up
		
		// Clean up window system state
		accumulatedTime = 0;
		audioTimeWindow = [];
		windowIndex = 0;
	}

	// =========================================================================
	//  Audio Time Window System (100ms / 4000 Timestamps)
	// =========================================================================
	
	static var audioTimeWindow:Array<Float> = [];
	static var windowIndex:Int = 0;
	static var accumulatedTime:Float = 0;
	static inline var WINDOW_SIZE:Int = 4000;
	
	static public function updateWithAudioTime(deltaTime:Float, playfield:PlayField, window:Window):Void {
		if (playfield == null) return;
		
		if (isPlaying()) {
			playfield.songPosition = MiniAudio.getPlaybackPosition();
		}
	}

	static function isPlaying():Bool {
		return MiniAudio.getMixerState() == MixerState.PLAYING;
	}

	static function isStopped():Bool {
		return MiniAudio.stopped();
	}

	/**
		The volume last APPLIED per decoder. A note hit writes 1 and a miss
		writes 0, so a chart hammers the same two values thousands of
		times: this skips the native call (and the volume-version bump the
		mixer thread reacts to) while the value did not change. -1 means
		"unknown" so the first write for a decoder always lands.
	**/
	static var appliedTrackVolume:Array<Float> = [];

	static function changeTrackVolume(index:Int, volume:Float):Void {
		if (index < 0)
			return;
		if (index < appliedTrackVolume.length && appliedTrackVolume[index] == volume)
			return;
		MiniAudio.amplify_decoder(index, volume);
		while (appliedTrackVolume.length <= index)
			appliedTrackVolume.push(-1.0);
		appliedTrackVolume[index] = volume;
	}

	static function init(header:Header):Void {
		var files:Array<String> = header.voicesDirs;
		files.unshift(header.instDir);
		load(files);
	}

	static function update(playField:PlayField, deltaTime:Float):Void {
		if (playField != null) {
			if (!playField.songEnded) {
				if (RenderingMode.enabled && playField.songPosition > length) {
					Sys.println('  [ Audio Pipeline ]   Stopping song playback due to rendering mode.\n');
					playField.onStopSong.dispatch(Chart.header);
				} else if (playField.songStarted && isStopped() && !playField.songEnded && !RenderingMode.enabled) {
					Sys.println('  [ Audio Pipeline ]   Stopping song playback due to stop condition.\n');
					playField.onStopSong.dispatch(Chart.header);
				}
			}

			// Editor mode owns its songPosition outright: while silent it is
			// FROZEN — it only ever moves through an explicit editor seek or
			// (once the pause keybind starts real playback) the real audio
			// clock below. The fake-clock delta advance never runs there;
			// that advance is what made the editor drift forward on its own.
			var editorFrozen = playField.playfieldEditorMode && !playField.songStarted;

			if (editorFrozen) {
				// Frozen: no clock of any kind advances the position.
			} else if (!playField.songStarted || playField.songEnded || RenderingMode.enabled) {
				playField.songPosition += deltaTime * Mixer.speed;
			} else {
				var window = lime.app.Application.current.window;
				updateWithAudioTime(deltaTime, playField, window);
			}
		}
	}

	private static var __cachedLatency(default, null):Int = 100;
	private static var __cachedLatency_times(default, null):Int;

	static inline function latency():Int {
		__cachedLatency_times++;
		if (__cachedLatency_times > 300) {
			__cachedLatency = MiniAudio.detectLatency();
			__cachedLatency_times = 0;
		}
		return __cachedLatency;
	}
}

enum abstract MixerState(Int) from Int to Int {
	var PLAYING = 1;
	var STOPPED = 2;
	var FINISHED = 3;
}