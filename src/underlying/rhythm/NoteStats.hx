package underlying.rhythm;

import haxe.Timer;

/**
 * Note-system functionality stats, built as one string in RAM and then
 * appended to a temp log file. It separates the REAL spawned elements
 * (render Note objects / slot bindings) from the 0.1 ms ghost overlaps,
 * so the two can be compared against the RAM numbers.
 *
 * Temp file: %TEMP%/fopv_note_stats.log (or %TMP%).
 * @since Development
**/
@:publicFields
class NoteStats {
	static var session:Int = 0;
	static var firstLog:Bool = true;
	static var lastLog:Float = 0;
	static var lastPos:Float = 0;

	// Session peaks (sampled at each stats line).
	static var peakActiveSlots:Int = 0;
	static var peakWindow:Int = 0;
	static var peakRenderNotes:Int = 0;

	// Cumulative counters (Float: a 1e9-note chart must not wrap Int).
	static var processed:Float = 0;     // notes fed by processNotes
	static var heads:Float = 0;         // notes that started a ghost head
	static var ghosted:Float = 0;       // notes that took a head's render row
	static var slotCalls:Float = 0;     // getNote calls (drawn notes)
	static var newSlots:Float = 0;      // new VirtualNote slot bindings
	static var newVirtualNotes:Float = 0; // new VirtualNote objects
	static var newRenderNotes:Float = 0;  // new GPU Note elements created
	static var newRenderSustains:Float = 0; // new GPU Sustain elements created

	// Current frame counters (the "single overlap value" for this frame).
	static var frameProcessed:Float = 0;
	static var frameHeads:Float = 0;
	static var frameGhosted:Float = 0;

	static function reset() {
		session++;
		firstLog = true;
		lastLog = Timer.stamp();
		lastPos = 0;
		peakActiveSlots = 0;
		peakWindow = 0;
		peakRenderNotes = 0;
		processed = 0;
		heads = 0;
		ghosted = 0;
		slotCalls = 0;
		newSlots = 0;
		newVirtualNotes = 0;
		newRenderNotes = 0;
		newRenderSustains = 0;
		frameProcessed = 0;
		frameHeads = 0;
		frameGhosted = 0;
	}

	inline static function beginFrame() {
		frameProcessed = 0;
		frameHeads = 0;
		frameGhosted = 0;
	}

	/** Called every frame; writes at most once every 2 seconds. */
	static function tick(system:NoteSystem, pos:Float) {
		lastPos = pos;
		var now = Timer.stamp();
		if (now - lastLog < 2.0)
			return;
		lastLog = now;
		log(system, pos, "periodic");
	}

	/** Called when the chart/note system is disposed: one final line. */
	static function log(system:NoteSystem, pos:Float, tag:String) {
		var pool = system.notePool;
		if (pool == null)
			return;
		var spawner = system.noteSpawner;

		// Live VirtualNote slots (real chart notes currently bound).
		var activeSlots = 0;
		var slots = pool.virtualNoteSlots;
		for (i in 0...slots.length)
			if (slots[i] != null)
				activeSlots++;

		var window = 0;
		if (spawner != null)
			window = Int64.toInt(Int64.sub(spawner.top, spawner.bottom));

		// Buffer sizes: elements and the CPU/GPU vertex bytes.
		var noteBufElems = 0;
		var noteBufBytes = 0;
		var sustainBufElems = 0;
		var sustainBufBytes = 0;
		try {
			if (NoteSystem.notesBuf != null) {
				noteBufElems = NoteSystem.notesBuf.length;
				noteBufBytes = @:privateAccess NoteSystem.notesBuf._bytes.length;
			}
			if (NoteSystem.sustainsBuf != null) {
				sustainBufElems = NoteSystem.sustainsBuf.length;
				sustainBufBytes = @:privateAccess NoteSystem.sustainsBuf._bytes.length;
			}
		} catch (e:Dynamic) {}

		// Chart store: the flat warm cache is 24 bytes per note; the open
		// trees hold the live-edit copies (normally zero in gameplay).
		var warmNotes = 0;
		var openNotes = 0;
		try {
			warmNotes = Int64.toInt(underlying.data.chart.File.getWarmNoteCount());
			openNotes = Int64.toInt(underlying.data.chart.File.getOpenNoteCount());
		} catch (e:Dynamic) {}
		var chartWarmMB = warmNotes * 24.0 / 1048576.0;

		if (tag != "dispose") {
			if (activeSlots > peakActiveSlots)
				peakActiveSlots = activeSlots;
			if (window > peakWindow)
				peakWindow = window;
			if (pool.prevNoteCount > peakRenderNotes)
				peakRenderNotes = pool.prevNoteCount;
		}

		var ghostPct = frameProcessed > 0 ? (frameGhosted / frameProcessed) * 100 : 0;
		var chartNotes = 0;
		try {
			chartNotes = Int64.toInt(underlying.data.chart.File.getLength());
		} catch (e:Dynamic) {}

		var line = '[NoteStats] $tag run=$session t=${fmt(Timer.stamp())}s pos=${Std.int(pos)} '
			+ 'chartNotes=$chartNotes window=$window peakWindow=$peakWindow '
			+ 'activeSlots=$activeSlots peakSlots=$peakActiveSlots '
			+ 'processedTotal=${Std.int(processed)} headsTotal=${Std.int(heads)} ghostedTotal=${Std.int(ghosted)} '
			+ 'frameNotes=${Std.int(frameProcessed)} frameHeads=${Std.int(frameHeads)} frameGhosts=${Std.int(frameGhosted)} ghostPct=${fmt(ghostPct)}% '
			+ 'slotCalls=${Std.int(slotCalls)} newSlots=${Std.int(newSlots)} newVirtualNotes=${Std.int(newVirtualNotes)} '
			+ 'renderNotesNew=${Std.int(newRenderNotes)} renderNotesLive=${pool.prevNoteCount} peakRenderNotes=$peakRenderNotes renderNoteStore=${pool.noteStore.length} noteStorePeak=${pool.peakNoteStore} '
			+ 'renderSustainsNew=${Std.int(newRenderSustains)} sustainStorePeak=${pool.peakSustainStore} freeNotes=${pool.freeNoteStore.length} freeSustains=${pool.freeSustainStore.length} '
			+ 'noteBufElems=$noteBufElems noteBufBytes=$noteBufBytes sustainBufElems=$sustainBufElems sustainBufBytes=$sustainBufBytes '
			+ 'chartWarmNotes=$warmNotes chartOpenNotes=$openNotes chartWarmMB=${fmt(chartWarmMB)}MB '
			+ 'gcUsage=${gcUsageMB()}MB gcCurrent=${gcCurrentMB()}MB gcReserved=${gcReservedMB()}MB';

		if (firstLog) {
			line = '=== NoteStats run $session ===\n' + line;
			firstLog = false;
		}

		// String exists in RAM first; only then touch the temp file.
		Sys.println(line);
		try {
			var dir = Sys.getEnv("TEMP");
			if (dir == null || dir == "")
				dir = Sys.getEnv("TMP");
			if (dir == null || dir == "")
				dir = ".";
			var out = sys.io.File.append(dir + "/fopv_note_stats.log");
			out.writeString(line + "\n");
			out.close();
		} catch (e:Dynamic) {}
	}

	static inline function fmt(v:Float):String {
		return Std.string(Math.round(v * 10) / 10);
	}

	static inline function gcMB(info:Int):Float {
#if cpp
		return Math.round(cpp.vm.Gc.memInfo64(info) / 1048576.0 * 10) / 10;
#else
		return 0.0;
#end
	}

	static inline function gcUsageMB():Float {
#if cpp
		return gcMB(cpp.vm.Gc.MEM_INFO_USAGE);
#else
		return 0.0;
#end
	}

	static inline function gcCurrentMB():Float {
#if cpp
		return gcMB(cpp.vm.Gc.MEM_INFO_CURRENT);
#else
		return 0.0;
#end
	}

	static inline function gcReservedMB():Float {
#if cpp
		return gcMB(cpp.vm.Gc.MEM_INFO_RESERVED);
#else
		return 0.0;
#end
	}
}
