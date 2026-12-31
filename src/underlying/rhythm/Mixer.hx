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
		speed = Math.min(Math.max(value, 0.1), 10);
		MiniAudio.setPlaybackRate(speed);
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

		appliedTrackVolume = [];
		for (i in 0...trackCount)
			appliedTrackVolume.push(-1.0);

		#if (cpp || hl)
		MiniAudio.setPlaybackRate(speed);
		#end

		AudioSampleUnified.onSongLoaded(trackCount);

		accumulatedTime = 0;
		audioTimeWindow = [];
		windowIndex = 0;

		Sys.println("  [ Audio Pipeline ]   Song initialized. (Length: " + Tools.formatTime(length, true) + ")");

		#if (cpp || hl)
		MiniAudio.setStretchEnabled(SaveData.state.preferences.timeStretch != false);
		#end
	}

	static public function startMusic():Void {
		MiniAudio.start();
		audioTimeWindow = [];
		windowIndex = 0;
	}

	static public function stopMusic():Void {
		MiniAudio.stop();
		audioTimeWindow = [];
		windowIndex = 0;
	}

	static public function destroyMusic():Void {
		MiniAudio.destroy();
		while (loadedFiles.pop() != null) {}
		loadedFiles = null;

		accumulatedTime = 0;
		audioTimeWindow = [];
		windowIndex = 0;
	}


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
		// Copy the voices list: unshifting straight into header.voicesDirs used to
		// put instDir at the front of the header's own voices array, so the header
		// editor showed and saved "Inst.ogg, Voices.ogg".
		var files:Array<String> = [];
		if (header.instDir != null && header.instDir != "")
			files.push(header.instDir);
		if (header.voicesDirs != null) {
			for (voice in header.voicesDirs) {
				if (voice == null || voice == "")
					continue;
				if (voice == header.instDir)
					continue;
				files.push(voice);
			}
		}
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

			var editorFrozen = playField.playfieldEditorMode && !playField.songStarted;

			if (editorFrozen) {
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