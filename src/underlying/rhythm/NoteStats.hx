package underlying.rhythm;

import haxe.Timer;
import sys.FileSystem;
import underlying.rhythm.NoteVB.VirtualNote;

/**
 * Note-system functionality stats, built as one string in RAM and then
 * appended to a temp log file. It separates the REAL spawned elements
 * (render Note objects / slot bindings) from the 0.1 ms ghost overlaps,
 * so the two can be compared against the RAM numbers.
 *
 * Also contains the temporary AO proof: for every finished AO group it
 * records the head's base alpha, its color alpha, addedAlpha and the
 * final shader alpha, split into normal 2-note, missed 2-note and
 * 3-note categories. It also logs process, texture, buffer and audio
 * memory probes.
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

	// --- Temporary AO proof (one sample per category) ---
	static var aoCalls:Int = 0;
	static var aoMaxSize:Int = 0;
	static var aoNormal2:Int = 0;
	static var aoMissed2:Int = 0;
	static var aoThree:Int = 0;
	static var aoNormal2Logged:Bool = false;
	static var aoMissed2Logged:Bool = false;
	static var aoThreeLogged:Bool = false;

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
		aoCalls = 0;
		aoMaxSize = 0;
		aoNormal2 = 0;
		aoMissed2 = 0;
		aoThree = 0;
		aoNormal2Logged = false;
		aoMissed2Logged = false;
		aoThreeLogged = false;
	}

	inline static function beginFrame() {
		frameProcessed = 0;
		frameHeads = 0;
		frameGhosted = 0;
	}

	/** The exact final head alpha the note shader computes. */
	inline static function aoFinal(base:Float, added:Float):Float {
		return Math.min(1.0, Math.max(0.0, base * (1.0 + added)));
	}

	/**
	 * Called when an AO head group ends (a new head replaces it). The
	 * head's base alpha lives in color.alpha; addedAlpha is the number
	 * of extra folded notes. The shader alpha is base * (1 + added).
	 */
	static function aoGroupEnd(head:VirtualNote, headNote:Note) {
		if (head == null || headNote == null)
			return;
		var size = Int64.toInt(head.notesInOne);
		if (size < 2)
			return;
		aoCalls++;
		if (size > aoMaxSize)
			aoMaxSize = size;
		var base = headNote.initialAlpha;
		var colorA = headNote.c.aF;
		var added = headNote.addedAlpha;
		var expected = aoFinal(base, added);
		var finalA = aoFinal(colorA, added);
		if (aoCalls <= 4)
			appendLine('[AoProof] group size=$size headBase=${fmt2(base)} colorA=${fmt2(colorA)} added=${fmt2(added)} final=${fmt2(finalA)}');

		if (size == 2 && base >= 0.99) {
			aoNormal2++;
			if (!aoNormal2Logged) {
				aoNormal2Logged = true;
				logAo("normal2", size, base, colorA, added, expected, finalA);
			}
		} else if (size == 2 && base <= 0.51) {
			aoMissed2++;
			if (!aoMissed2Logged) {
				aoMissed2Logged = true;
				logAo("missed2", size, base, colorA, added, expected, finalA);
			}
		} else if (size >= 3) {
			aoThree++;
			if (!aoThreeLogged) {
				aoThreeLogged = true;
				logAo("three", size, base, colorA, added, expected, finalA);
			}
		}
	}

	static function logAo(tag:String, size:Int, base:Float, colorA:Float, added:Float, expected:Float, finalA:Float) {
		appendLine('[AoProof] $tag size=$size headBase=${fmt2(base)} colorA=${fmt2(colorA)} '
			+ 'added=${fmt2(added)} final=${fmt2(finalA)} expected=${fmt2(expected)}');
	}

	inline static function fmt2(v:Float):String {
		return Std.string(Math.round(v * 100) / 100);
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
		// Both forms now hold only the 24 B note: the closed flat cache and
		// the open HLQT leaf. Report them separately and together.
		var chartWarmMB = warmNotes * 24.0 / 1048576.0;
		var chartOpenMB = openNotes * 24.0 / 1048576.0;
		var chartCoreMB = (warmNotes + openNotes) * 24.0 / 1048576.0;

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

		// --- Memory probes: process / GPU (textures+buffers) / audio ---
		var procWS = -1.0;
		var procPriv = -1.0;
#if cpp
		try {
			procWS = underlying.data.chart.File.getProcessWorkingSetMB();
			procPriv = underlying.data.chart.File.getProcessPrivateMB();
		} catch (e:Dynamic) {}
#end
		var texVRAM = 0.0;
		try {
			texVRAM = tooling.fun.TextureSystem.VRAMBytes() / 1048576.0;
		} catch (e:Dynamic) {}

		var audioTracks = 0;
		var audioCh = 2;
		var audioPCM = 0.0;
		var audioFilesMB = 0.0;
		try {
			audioTracks = Mixer.trackCount;
			audioCh = AudioSampleUnified.surroundEnabled ? 4 : 2;
			audioPCM = (Mixer.length / 1000.0) * Mixer.sampleRate * audioCh * 4.0 * audioTracks / 1048576.0;
			if (Mixer.loadedFiles != null) {
				for (f in Mixer.loadedFiles) {
					if (FileSystem.exists(f))
						audioFilesMB += FileSystem.stat(f).size / 1048576.0;
				}
			}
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
			+ 'chartWarmNotes=$warmNotes chartOpenNotes=$openNotes chartWarmMB=${fmt(chartWarmMB)}MB chartOpenMB=${fmt(chartOpenMB)}MB chartCoreMB=${fmt(chartCoreMB)}MB '
			+ 'gcUsage=${gcUsageMB()}MB gcCurrent=${gcCurrentMB()}MB gcReserved=${gcReservedMB()}MB '
			+ 'procWS=${fmt(procWS)}MB procPriv=${fmt(procPriv)}MB '
			+ 'gpuTexMB=${fmt(texVRAM)}MB gpuNoteBufMB=${fmt(noteBufBytes / 1048576.0)}MB gpuSustainBufMB=${fmt(sustainBufBytes / 1048576.0)}MB '
			+ 'audioTracks=$audioTracks audioCh=$audioCh audioFilesMB=${fmt(audioFilesMB)} audioPCMEstMB=${fmt(audioPCM)}';

		if (firstLog) {
			line = '=== NoteStats run $session ===\n' + line;
			firstLog = false;
			appendLine('[AoProof] formula normal2 base=1.00 added=1.00 final=${fmt2(aoFinal(1.0, 1.0))}');
			appendLine('[AoProof] formula missed2 base=0.50 added=1.00 final=${fmt2(aoFinal(0.5, 1.0))}');
			appendLine('[AoProof] formula three base=1.00 added=2.00 final=${fmt2(aoFinal(1.0, 2.0))}');
		}

		// String exists in RAM first; only then touch the temp file.
		appendLine(line);

		if (tag == "dispose")
			appendLine('[AoProof] groups=$aoCalls maxSize=$aoMaxSize normal2=$aoNormal2 missed2=$aoMissed2 three=$aoThree');
	}

	static function appendLine(line:String) {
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
