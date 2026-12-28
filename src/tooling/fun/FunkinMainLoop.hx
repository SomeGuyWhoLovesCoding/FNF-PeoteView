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
		// Use BALANCED, not PRECISION: the PRECISION profile never lets Lime's
		// native Windows loop wait on the OS frame timer, so after sleeping in
		// short SDL chunks it busy-waits (spins) out the rest of every frame,
		// burning CPU even at 60 fps. BALANCED lets it sleep on the
		// high-resolution waitable timer instead. timePrecision stays
		// HIGH_RESOLUTION, and uncapped capture (UncapMode.SOFT) still runs
		// unthrottled whatever the profile.
		Application.current.configureFrameTiming(FrameProfile.BALANCED, FRAMEOPTS, vsync ? VSyncMode.ADAPTIVE : VSyncMode.OFF);
		#end
	}
}
