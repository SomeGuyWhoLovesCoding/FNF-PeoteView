package tooling.fun;

#if LIME_840
import lime.app.FrameProfile;
import lime.app.FrameOptions;
import lime.app.TimePrecision;
import lime.app.BusyWaitMode;
import lime.app.UncapMode;
import lime.app.VSyncMode;
#end

/**
	This main loop is set up with specific configurations needed for it to work.
**/
@:publicFields
class FunkinMainLoop {
	static var FRAMERATE:Float = 60;
	#if LIME_840
	static var FRAMEOPTS:FrameOptions;
	#end

	static function run(frameRate:Float, uncapped:Bool, vsync:Bool = false) {
		#if LIME_840
		FRAMEOPTS = {
			timePrecision: TimePrecision.HIGH_RESOLUTION,
			busyWait: BusyWaitMode.AUTO,
			uncapMode: uncapped ? UncapMode.SOFT : UncapMode.OFF
		};
		#end
		var uncappedModeStr:String = uncapped ? "Soft" : "Off";
		Sys.println('[ System ] Framerate set to $frameRate with uncapped mode set to ${uncappedModeStr} and vsync set to ${vsync}');
		Application.current.window.frameRate = FRAMERATE = frameRate;
		#if LIME_840
		// Use BALANCED, not PRECISION: the PRECISION profile makes Lime's native
		// loop busy-wait (spin) for the rest of every frame on Windows instead of
		// waiting on the OS timer, which burns a large part of a CPU core even at
		// 60 fps. timePrecision is still HIGH_RESOLUTION, and uncapped capture
		// (UncapMode.SOFT) still runs unthrottled whatever the profile.
		Application.current.configureFrameTiming(FrameProfile.BALANCED, FRAMEOPTS, vsync ? VSyncMode.ADAPTIVE : VSyncMode.OFF);
		#end
	}
}
