package underlying.rhythm;

/**
 * Note spawning window driven by song time instead of global note indexes.
 *
 * The live window is [bottomTime, topTime) in milliseconds, the same unit
 * as the playhead position. The native core streams the notes in that time
 * range (File.timePrepare / timeNext / timePos / timeDur / timeKind /
 * timeId), decoding one-second shards block by block. When the gap from the
 * last emitted note to the next one is below 0.005 ms (SKIP_GAP_SECONDS),
 * the core skips the dense run by binary search; notes at the same position
 * (chords) are always kept.
 *
 * Global note ids are still carried through the stream (timeId) so the
 * note pool keeps its sparse slot bindings.
 * @since Development
 */
@:publicFields
class NoteSpawner {
	// Window edges in song-position milliseconds:
	//   bottomTime = pos - despawnDist  (older notes leave the window)
	//   topTime    = pos + spawnDist    (notes before this are admitted)
	var bottomTime:Float;
	var topTime:Float;

	// Gameplay censor cursor in milliseconds: notes before this time have
	// already run their miss side effects (after a forward jump) and are
	// not streamed again until the next reset.
	var minBottomTime:Float = -1e18;

	// Global id bounds matching [bottomTime, topTime), kept for the note
	// pool (slot compaction / window recycling).
	var windowLoId:Int64 = 0;
	var windowHiId:Int64 = 0;

	var _lastBottomTime:Float = 0;
	var _lastTopTime:Float = 0;

	// ms domain (songPosition's unit).
	var spawnDist:Float = 1300;
	var despawnDist:Float = 300;

	var curTopNote(default, null):MetaNote;
	var curBottomNote(default, null):MetaNote;

	var parent(default, null):NoteSystem;

	function new(parent:NoteSystem) {
		this.parent = parent;
		bottomTime = 0;
		topTime = 0;
		minBottomTime = -1e18;
	}

	var timeSpentOnIt:Float = 0;
	var timeSpentOnItIncrement:Float = 0;

	// ONE flat feed record for the whole stream loop.
	var cmd = new MetaNoteCmd();
	var ghostHeadPos:Array<Float> = [];
	var ghostHeadType:Array<Int> = [];
	var ghostHeadDur:Array<Float> = [];

	// Notes tighter than 0.1 ms on the SAME lane/type/duration draw on the
	// head note's row. Same-position notes (a stack or chord) are never
	// dropped.
	static var GHOST_WINDOW_SECONDS:Float = 0.0001;

	// 0.005 ms in seconds: dense runs below this positive gap are skipped
	// by the core's binary search for the Haxe spawner.
	static var SKIP_GAP_SECONDS:Float = 0.000005;

	// Index distance above which an editor position move is a JUMP, not a
	// scroll.
	static var FAST_WINDOW_WALK:Int = 1024;

	// Set by the light reset (onChartMutated) so the binary-search edge
	// recycle runs exactly once per mutation.
	var notePoolNeedsEdgeRecycle:Bool = false;

	inline function toSec(ms:Float):Float {
		return ms / MetaNote.MS_PER_SECOND;
	}

	function update(pos:Float) {
		_lastBottomTime = bottomTime;
		_lastTopTime = topTime;

		var editorMode = parent.parent.playfieldEditorMode;
		if (editorMode)
			minBottomTime = -1e18;

		if (editorMode)
			syncEditorWindow(pos);
		else
			cullTimes(pos);

		if (parent.movingBackward) {
			for (i in 0...parent.strumlines.length) {
				var strumline = parent.strumlines[i];
				for (j in 0...strumline.receptors.length) {
					var receptor = strumline.receptors[j];
					receptor.noteToHit = null;
					receptor.noteToHit_index = 0;
				}
			}
		}

		processNotes(pos);
	}

	function processNotes(pos:Float) {
		var lanes = parent.strumlines.length;
		if (lanes == 0)
			return;

		var scrollSpeed = parent.parent.scrollSpeed;
		while (ghostHeadPos.length < lanes) {
			ghostHeadPos.push(-1e9);
			ghostHeadType.push(-1);
			ghostHeadDur.push(-1);
		}
		for (l in 0...lanes) {
			ghostHeadPos[l] = -1e9;
			ghostHeadType[l] = -1;
			ghostHeadDur[l] = -1;
		}

		var fromMs = bottomTime;
		if (minBottomTime > fromMs)
			fromMs = minBottomTime;
		var toMs = topTime;
		if (!(toMs > fromMs))
			return;

		// Stream the window from the core. Gameplay skips < 0.005 ms dense
		// runs by binary search; the editor streams every note so dense notes
		// stay visible and editable.
		var skipGap = parent.parent.playfieldEditorMode ? 0.0 : SKIP_GAP_SECONDS;
		File.timePrepare(toSec(fromMs), toSec(toMs), skipGap);
		while (File.timeNext()) {
			var p = File.timePos();
			var d = File.timeDur();
			var k = File.timeKind();
			var id = File.timeId();
			cmd.setFields(p, d, k);
			var lane = cmd.lane;
			if (lane < 0)
				lane = 0;
			else if (lane >= lanes)
				lane = lanes - 1;
			var hp = ghostHeadPos[lane];
			if (cmd.position > hp
				&& cmd.position - hp <= GHOST_WINDOW_SECONDS
				&& cmd.type == ghostHeadType[lane] && cmd.duration == ghostHeadDur[lane]) {
				cmd.renderPosition = hp;
			} else {
				ghostHeadPos[lane] = cmd.position;
				ghostHeadType[lane] = cmd.type;
				ghostHeadDur[lane] = cmd.duration;
			}
			var diff = (MetaNote.metaNotePositionToSongTime(cmd.renderPosition) - pos) * scrollSpeed;
			parent.drawNote(pos, cmd, diff, id);
		}
	}

	/**
	 * Slides the time window with the playhead and recycles the pool
	 * bindings that scrolled out on either side.
	 */
	function cullTimes(pos:Float) {
		var newBottom = pos - despawnDist;
		var newTop = pos + spawnDist;
		if (newBottom == bottomTime && newTop == topTime)
			return;
		var oldLo = windowLoId;
		var oldHi = windowHiId;
		bottomTime = newBottom;
		topTime = newTop;
		var newLo = File.lowerBoundPos(toSec(newBottom));
		var newHi = File.upperBoundPos(toSec(newTop));
		if (newLo > oldLo && oldHi > oldLo) {
			var rHi = newLo < oldHi ? newLo : oldHi;
			if (rHi > oldLo)
				parent.notePool.recycleWindowRange(oldLo, rHi);
		}
		if (newHi < oldHi && oldHi > oldLo) {
			var rLo = newHi > oldLo ? newHi : oldLo;
			if (oldHi > rLo)
				parent.notePool.recycleWindowRange(rLo, oldHi);
		}
		windowLoId = newLo;
		windowHiId = newHi;
		parent.notePool.compactSlots(newLo, newHi);
	}

	/**
	 * Editor window sync: move the time edges with the incremental cull;
	 * on a long jump recycle the whole old strip in one pass.
	**/
	function syncEditorWindow(pos:Float) {
		var newBottom = pos - despawnDist;
		var newTop = pos + spawnDist;
		if (newBottom == bottomTime && newTop == topTime)
			return;
		var probeBottom = File.lowerBoundPos(toSec(newBottom));
		var probeTop = File.upperBoundPos(toSec(newTop));
		var db = Int64.toInt(probeBottom) - Int64.toInt(windowLoId);
		var dt = Int64.toInt(probeTop) - Int64.toInt(windowHiId);
		if (db < 0) db = -db;
		if (dt < 0) dt = -dt;
		if (db + dt > FAST_WINDOW_WALK) {
			jumpWindow(newBottom, newTop, probeBottom, probeTop);
		} else {
			bottomTime = newBottom;
			topTime = newTop;
			// Recycle only the strips that left the window.
			var oldLo = windowLoId;
			var oldHi = windowHiId;
			if (probeBottom > oldLo && oldHi > oldLo) {
				var rHi = probeBottom < oldHi ? probeBottom : oldHi;
				if (rHi > oldLo) parent.notePool.recycleWindowRange(oldLo, rHi);
			}
			if (probeTop < oldHi && oldHi > oldLo) {
				var rLo = probeTop > oldLo ? probeTop : oldLo;
				if (oldHi > rLo) parent.notePool.recycleWindowRange(rLo, oldHi);
			}
			windowLoId = probeBottom;
			windowHiId = probeTop;
			parent.notePool.compactSlots(probeBottom, probeTop);
		}
		parent.notePool.reserveWindow(windowLoId, windowHiId);
	}

	function jumpWindow(newBottom:Float, newTop:Float, probeBottom:Int64, probeTop:Int64) {
		parent.notePool.recycleWindowRange(windowLoId, windowHiId);
		bottomTime = newBottom;
		topTime = newTop;
		windowLoId = probeBottom;
		windowHiId = probeTop;
		parent.notePool.compactSlots(probeBottom, probeTop);
		curBottomNote = null;
		curTopNote = null;
	}

	function recycleWindowForEdit() {
		parent.notePool.recycleWindowRange(windowLoId, windowHiId);
	}

	inline function windowNoteCount():Int {
		var v = Int64.toInt(Int64.sub(windowHiId, windowLoId));
		return v > 0 ? v : 0;
	}

	function resetNotes(songPosition:Float, pushToOffset:Float = 0, resetStrumlinesAfter:Bool = true, lightReset:Bool = false) {
		var pf = parent.parent;
		if (pf.disposed || pf.died)
			return;

		if (!lightReset)
			parent.notePool.reset();
		else
			notePoolNeedsEdgeRecycle = true;

		var len = File.getLength();
		var songPos = songPosition;   // ms
		if (len <= 0) {
			bottomTime = songPos - despawnDist;
			topTime = songPos + spawnDist;
			windowLoId = 0;
			windowHiId = 0;
			minBottomTime = songPos + pushToOffset;
			return;
		}

		// Time window mirrors the cull semantics:
		//   bottom = first note not yet despawned  (notePos >= songPos - despawnDist)
		//   top    = first note outside spawn range (notePos < songPos + spawnDist)
		var newBottomTime = songPos - despawnDist;
		var newTopTime = songPos + spawnDist;

		if (notePoolNeedsEdgeRecycle) {
			notePoolNeedsEdgeRecycle = false;
			parent.notePool.recycleWindowRange(windowLoId, windowHiId);
		}

		bottomTime = newBottomTime;
		topTime = newTopTime;
		windowLoId = File.lowerBoundPos(toSec(newBottomTime));
		windowHiId = File.upperBoundPos(toSec(newTopTime));
		minBottomTime = songPos + pushToOffset;

		// curBottomNote/curTopNote are not materialized here: building a
		// MetaNote is not needed by the streamed render loop.
		curBottomNote = null;
		curTopNote = null;

		if (resetStrumlinesAfter && !lightReset)
			parent.resetStrumlines();
	}
}
