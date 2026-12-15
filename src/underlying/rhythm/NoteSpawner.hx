package underlying.rhythm;

/**
 * This is where notes behave when interconnected to the note system.
 * The behavior pass COUNTS EVERY NOTE: processNotes draws — and therefore
 * judges — each note in the window on its own real timing. Notes within
 * 0.1 ms on the same lane/type/duration are fed the head note's RENDER
 * row only; the ambient note occlusion that folds those pixels lives in
 * the render block (NoteSystem.renderVirtualNotes / renderVirtualSustains),
 * decoupled from this pass, so combo counting stays 100% accurate.
 * @since Development
 */
@:publicFields
class NoteSpawner {
	var bottom:Int64;
	var top:Int64;

	// F12: minBottom is per-session state (the lowest note index whose miss
	// side effects have already run), so it is an INSTANCE field — as a
	// static it survived any dispose that was skipped (crash paths) and a
	// new session inherited a stale value from a previous chart, silently
	// censoring its window (invisible, un-judged notes until the playhead
	// passed the stale index). Initialized per instance below.
	var minBottom:Int64 = -1;

	var _lastbottom:Int64;
	var _lasttop:Int64;

	// ms domain (songPosition's unit): the note-reading paths convert
	// the note's seconds-position through metaNotePositionToSongTime.
	var spawnDist:Float = 1300;
	var despawnDist:Float = 300;

	var curTopNote(default, null):MetaNote;
	var curBottomNote(default, null):MetaNote;

	var parent(default, null):NoteSystem;

	function new(parent:NoteSystem) {
		this.parent = parent;

		bottom = 0;
		top = 0;
		minBottom = -1; // F12: fresh session, fresh censor guard
	}

	var timeSpentOnIt:Float = 0;
	var timeSpentOnItIncrement:Float = 0;

	// ONE flat feed record for the whole loop. File.readCmd refills it
	// per note; NotePool copies it into the stable per-slot MetaNote.
	var cmd = new MetaNoteCmd();
	// One ghost head per lane, reset each frame. A separate cmd for the
	// cull probes so they do not allocate a MetaNote per note.
	var cullCmd = new MetaNoteCmd();
	// Separate record for the AO skipper's forward reads, so a skip probe
	// never overwrites the note being drawn.
	var skipCmd = new MetaNoteCmd();
	var ghostHeadPos:Array<Float> = [];
	var ghostHeadType:Array<Int> = [];
	var ghostHeadDur:Array<Float> = [];
	// notes AO diagnostics: the head's column and global index, so the log
	// can name the exact leftover overlap (see NoteAOLog).
	var ghostHeadCol:Array<Int> = [];
	var ghostHeadNote:Array<Int64> = [];
	// noteAO.log: one banner per spawner session.
	var aoLogStarted:Bool = false;

	// Notes tighter than 0.1 ms on the SAME lane/type/duration draw on the
	// head note's row, so the render-side ambient-occlusion fold can merge
	// their sprites. Every note still draws and judges on its own index;
	// same-position notes (a stack or chord) are never dropped.
	static var GHOST_WINDOW_SECONDS:Float = 0.0001;

	// AO skipper window (0.05 ms, seconds). One note is drawn per group:
	// a native binary search finds the end of the window, the notes in it
	// that share lane/type/duration are counted, and that count rides on
	// the drawn note as its overlap value. So a 0.05 ms burst of a thousand
	// notes costs ONE draw instead of a thousand.
	static var AO_SKIP_SECONDS:Float = 0.00005;

	// Index distance above which an editor position move is a JUMP, not a
	// scroll. Below it the incremental cull walk is the cheaper path;
	// above it the window is re-derived from the native bound queries.
	static var FAST_WINDOW_WALK:Int = 1024;

	// Set by the light reset (onChartMutated) so the binary-search edge
	// recycle runs exactly once per mutation — after the new window is
	// derived, before the edges take effect (v3.8.7).
	var notePoolNeedsEdgeRecycle:Bool = false;

	function update(pos:Float) {
		if (!aoLogStarted) {
			aoLogStarted = true;
			NoteAOLog.begin('note AO session start');
		}
		_lastbottom = bottom;
		_lasttop = top;

		// EDITOR MODE: the render path is pure (no judgement writes, no
		// miss/hit side effects), so the gameplay-only minBottom guard —
		// which exists to stop processNotes re-running miss side effects
		// on already-judged notes after a forward jump — must not censor
		// the window there. Clamp it to 0 per pass: every note between
		// bottom and top must draw, including ones behind the frozen
		// playhead (same as the un-paused editor at position 0 on entry).
		// Gameplay keeps its stored value untouched.
		var editorMode = parent.parent.playfieldEditorMode;
		if (editorMode)
			minBottom = 0;

		// A big position move (editor wheel notch, Ctrl+seek, pan, fling)
		// would make the incremental cull walk EVERY note in between, one
		// chart read — three FFI crossings — at a time: tens of thousands
		// on a dense chart, which is the editor scroll freeze. Above the
		// walk threshold the window is re-derived by native bound query
		// and the old strip is recycled in one pass instead.
		//
		// Editor only: gameplay's window moves with the playhead (a few
		// notes per frame), and a jump there must not skip a miss.
		// Warm the shards around the playhead on the native worker thread
		// so the reads below never decode a cold segment on this thread.
		// Notes stay compressed in RAM until the worker reaches them.
		File.prefetchChart(MetaNote.floatToMetaNotePosition(pos), 10.0);

		if (editorMode)
			syncEditorWindow(pos);
		else {
			cullTop(pos);
			cullBottom(pos);
		}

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
		// pos is already latency-corrected noteTime as Int64 from PlayField
		// No conductor.offset adjustment needed

		// === COUNT EVERY NOTE ===
		// Every note in the window is drawn — and therefore judged — on its
		// own timing here. The ambient-occlusion overlap folding no longer
		// happens in this behavior pass: it moved to the render block
		// (NoteSystem.renderVirtualNotes / renderVirtualSustains), which is
		// decoupled from note behavior. Each note is counted, judged and
		// scored individually (100% accurate combo counting); only the
		// PIXELS fold, purely visually, at render time.

		var i = (minBottom != -1 && bottom < minBottom) ? minBottom : bottom;
		var scrollSpeed = parent.parent.scrollSpeed;
		// 0.1 ms ghost overlap chain, reset every frame. A note tighter
		// than the window on the same lane/type/duration takes the head's
		// row; it is still drawn and judged, so no note is lost.
		var lanes = parent.strumlines.length;
		while (ghostHeadPos.length < lanes) {
			ghostHeadPos.push(-1e9);
			ghostHeadType.push(-1);
			ghostHeadDur.push(-1);
			ghostHeadCol.push(-1);
			ghostHeadNote.push(-1);
		}
		for (l in 0...lanes) {
			ghostHeadPos[l] = -1e9;
			ghostHeadType[l] = -1;
			ghostHeadDur[l] = -1;
			ghostHeadCol[l] = -1;
			ghostHeadNote[l] = -1;
		}

		while (i < top) {
			if (lanes == 0)
				break; // no receptors available; nothing can be drawn
			// Flat feed: no MetaNote allocation in the hot loop.
			//
			// REUSE OVER RE-READ: a note that kept its pooled binding from
			// the previous frame is not read from the chart again — the
			// binding proves the note at this index is unchanged, and a
			// scroll keeps almost every visible note. That removes three
			// FFI crossings per unchanged note per frame; only the notes
			// that scrolled INTO the window are read.
			var bound = parent.notePool.peekNote(i);
			if (bound != null)
				cmd.setFields(bound.position, bound.duration, bound.kindWord);
			else
				File.readCmd(i, cmd);
			var lane = cmd.lane;
			if (lane < 0)
				lane = 0;
			else if (lane >= lanes)
				lane = lanes - 1;

			// === AO SKIPPER (0.05 ms, one binary search per group) ===
			// The binary search gives the end of the time window; the short
			// forward walk only checks that the notes in it are the SAME
			// visible note (same lane, type and duration). Every match is
			// skipped: it is not drawn and not judged on its own. The head
			// ships the group size as overlapCount, and the render turns
			// that into the sprite's addedAlpha.
			var headIndex = i;
			var overlap = 1;
			var limit = cmd.position + AO_SKIP_SECONDS;
			var hi = File.upperBoundPos(limit); // first index ABOVE the window
			if (hi > top)
				hi = top;
			var m = Int64.add(i, 1);
			while (m < hi) {
				File.readCmd(m, skipCmd);
				if (skipCmd.position > limit)
					break;
				if (skipCmd.lane != cmd.lane || skipCmd.type != cmd.type || skipCmd.duration != cmd.duration)
					break;
				overlap++;
				m = Int64.add(m, 1);
			}
			cmd.overlapCount = overlap;

			// noteAO.log: the skipper folded a whole 0.05 ms group into
			// this one note.
			if (overlap > 1)
				NoteAOLog.note('AO SKIP lane=$lane index=${cmd.index} pos=${cmd.position} dur=${cmd.duration} type=${cmd.type} overlap=$overlap first=$headIndex last=${m - 1}');

			var hp = ghostHeadPos[lane];
			var sameRow = cmd.position > hp && cmd.position - hp <= GHOST_WINDOW_SECONDS;
			if (sameRow && cmd.type == ghostHeadType[lane] && cmd.duration == ghostHeadDur[lane]) {
				// Same lane/type/duration and within 0.1 ms of the head:
				// render on the head's row. Do NOT move the head, or the
				// rest of the chain drifts off the head row.
				cmd.renderPosition = hp;
				NoteAOLog.note('AO GHOST lane=$lane index=${cmd.index} pos=${cmd.position} head=$hp type=${cmd.type} dur=${cmd.duration} id=$headIndex');
			} else {
				// noteAO.log: same strumline, column and row, but type or
				// duration differs — the fold cannot merge these, so the
				// overlap stays visible.
				if (sameRow && cmd.index == ghostHeadCol[lane])
					NoteAOLog.note('AO KEPT lane=$lane index=${cmd.index} pos=${cmd.position} head=$hp type=${cmd.type}/${ghostHeadType[lane]} dur=${cmd.duration}/${ghostHeadDur[lane]} id=$headIndex headId=${ghostHeadNote[lane]}');
				ghostHeadPos[lane] = cmd.position;
				ghostHeadType[lane] = cmd.type;
				ghostHeadDur[lane] = cmd.duration;
				ghostHeadCol[lane] = cmd.index;
				ghostHeadNote[lane] = headIndex;
			}
			var diff = (MetaNote.metaNotePositionToSongTime(cmd.renderPosition) - pos) * scrollSpeed;
			// Draw the head only; m is where the skipped group ended.
			parent.drawNote(pos, cmd, diff, headIndex);
			i = m;
		}

		NoteAOLog.flush();
	}

	/**
	 * Editor window sync: slide the window with the incremental cull when
	 * the move is short, jump it when the move is long. The two native
	 * bound queries that make the decision are segment-directed (at most
	 * one unit decodes) and cost the same as a single note read.
	 *
	 * The jump bounds mirror NoteSpawner.resetNotes — the window re-derive
	 * the editor already uses for seeks and chart edits — so the value
	 * semantics are unchanged; only the WAY the edges are reached is.
	**/
	function syncEditorWindow(pos:Float) {
		var probeBottom = File.lowerBoundPos(MetaNote.floatToMetaNotePosition(pos - despawnDist));
		var probeTop = File.upperBoundPos(MetaNote.floatToMetaNotePosition(pos + spawnDist));
		var db = Int64.toInt(probeBottom) - Int64.toInt(bottom);
		var dt = Int64.toInt(probeTop) - Int64.toInt(top);
		if (db < 0)
			db = -db;
		if (dt < 0)
			dt = -dt;
		if (db + dt <= FAST_WINDOW_WALK) {
			cullTop(pos);
			cullBottom(pos);
		} else {
			jumpWindow(probeBottom, probeTop);
		}
		// Pre-size the sprite buffers for this window: a dense section
		// otherwise grows them 256 sprites at a time, and every growth
		// rebuilds the GL buffer (see NotePool.reserveWindow).
		parent.notePool.reserveWindow(bottom, top);
	}

	/**
	 * Moves the window edges onto freshly queried bounds in ONE step. The
	 * jump skips the per-index despawn that recycles a binding as its note
	 * leaves the window, so the WHOLE old strip is recycled here instead —
	 * O(window), the same order as one frame's render pass. This frame's
	 * processNotes then re-binds the new window from the free stacks, so
	 * nothing is allocated.
	**/
	function jumpWindow(newBottom:Int64, newTop:Int64) {
		parent.notePool.recycleWindowRange(bottom, top);
		bottom = newBottom;
		top = newTop;
		parent.notePool.compactSlots(bottom, top);
		var len = File.getLength();
		curBottomNote = bottom < len ? File.getNote(bottom) : null;
		curTopNote = top < len ? File.getNote(top) : null;
	}

	function cullTop(pos:Float) {
		var len = File.getLength();

		// === FORWARD: Include notes now within spawn range ===
		while (top < len) {
			File.readCmd(top, cullCmd);
			if (MetaNote.metaNotePositionToSongTime(cullCmd.position) - pos >= spawnDist)
				break;
			++top;
		}

		// === BACKWARD: Exclude notes now too far ahead ===
		// No `top > bottom` cross-guard: on a backward seek out of an
		// empty section, `top` must be allowed to walk BELOW the stale
		// `bottom` (the window is transiently inverted) so it can reach
		// the first note within spawn range of the new position. The
		// range condition alone is the correct bound — and since
		// despawnDist < spawnDist, `bottom <= top` re-establishes itself
		// as an invariant once both culls have run. The old guard is what
		// wedged the renderer in empty sections (top == bottom could
		// never move backward).
		while (top > 0) {
			File.readCmd(top - 1, cullCmd);
			if (MetaNote.metaNotePositionToSongTime(cullCmd.position) - pos < spawnDist)
				break;
			--top;
		}

		if (top < len)
			curTopNote = File.getNote(top);
	}

	function cullBottom(pos:Float) {
		var len = File.getLength();

		// === FORWARD: Exclude notes that have despawned ===
		while (bottom < len) {
			File.readCmd(bottom, cullCmd);
			var despawnCheck = pos - cullCmd.duration * MetaNote.MS_PER_SECOND - MetaNote.metaNotePositionToSongTime(cullCmd.position);
			if (despawnCheck <= despawnDist)
				break;
			var notePool = parent.notePool;
			notePool.putNote(cullCmd, bottom);
			notePool.putSustain(cullCmd, bottom);
			++bottom;
		}

		// === BACKWARD: Include notes now back in range ===
		// No `bottom < top` cross-guard, same reasoning as cullTop's
		// backward loop: a backward seek can transiently invert the window
		// (bottom must walk DOWN from a stale-high value while top has
		// already moved). The despawn range condition alone bounds the
		// loop; `bottom <= top` re-establishes itself because despawnDist
		// < spawnDist. The old guard is the other half of the empty-window
		// wedge (an empty section scrolled INTO could never reopen
		// backward either).
		while (bottom > 0) {
			File.readCmd(bottom - 1, cullCmd);
			var despawnCheck = pos - cullCmd.duration * MetaNote.MS_PER_SECOND - MetaNote.metaNotePositionToSongTime(cullCmd.position);
			if (despawnCheck > despawnDist)
				break;
			--bottom;
		}

		// F7: reclaim the dead slot prefix once it dwarfs the live window
		// — a long forward scroll otherwise leaves one dead (null) entry
		// per chart note in the global-indexed slot arrays forever.
		parent.notePool.compactSlots(bottom, top);

		if (bottom < len)
			curBottomNote = File.getNote(bottom);
	}

	// v3.8.7 + F4: full-strip recycle for structural edits detected at
	// recycle time (NotePool.putNote/putSustain identity mismatch). The
	// light-reset strip is measured from the window edges; this variant
	// covers the UNION of the window and the minBottom cursor — every
	// slot key a shifted binding can be parked in — because processNotes
	// starts iterating at max(minBottom, bottom) and bindings between
	// minBottom and bottom were never recycled by the measured strip.
	function recycleWindowForEdit() {
		var lo = bottom;
		var hi = top;
		if (minBottom != -1 && minBottom < lo)
			lo = minBottom;
		parent.notePool.recycleWindowRange(lo, hi);
	}

	// resetStrumlinesAfter: the per-edit path (NoteSystem.onSongPositionJump)
	// already ran resetStrumlines() itself before calling in, so it passes
	// false and the duplicate rebuild (movement LUTs over every lane x 4097,
	// receptor repositions, notesBuf GPU flush) is skipped. Every other
	// caller keeps the default true and resets exactly once, here at the
	// end, as before.
	//
	// lightReset: the chart-mutation path (NoteSystem.onChartMutated —
	// every editor add/remove/replace/undo/paste). A chart edit does not
	// move the playhead, reposition receptors, or touch scroll
	// direction/speed/formula — the inputs of all the heavyweight reset
	// work are UNCHANGED, so none of it applies. What an edit does
	// invalidate is the window's global indexes (the store re-sorted):
	// those are re-derived below by binary search, O(log n). Skipped in
	// light mode: notePool.reset() (notesBuf clear + receptor re-add +
	// next-frame re-acquire and full re-upload of every visible note)
	// and the tail resetStrumlines() (per-lane 4097-entry LUT rebuild +
	// per-strumline notesBuf.update() GPU flush + per-receptor
	// ReceptorTimer allocation). The render pool reconciles itself on
	// the next frame via beginFrame/endFrame — the exact mechanism the
	// frozen seek relies on, where notes slide in and out of the window
	// with no reset at all (PlayFieldEditorMode.seekTo, frozen branch).
	//
	// v3.8.7: the binary search JUMPS the window edges, so slot
	// bindings that fell outside the new window would never be recycled
	// by the cull loops the search replaced (the leak: free stacks
	// deplete one binding per edit while the slots hold refs into a
	// store the edit may have erased). recycleWindowEdges recycles
	// exactly the two edge strips the window no longer covers — O(shift)
	// — before the new edges take effect.
	function resetNotes(songPosition:Float, pushToOffset:Float = 0, resetStrumlinesAfter:Bool = true, lightReset:Bool = false) {
		var pf = parent.parent;
		if (pf.disposed || pf.died)
			return;

		if (!lightReset)
			parent.notePool.reset();
		else
			notePoolNeedsEdgeRecycle = true;

		var len = File.getLength();
		if (len <= 0)
			return;

		var songPos = songPosition;   // ms
		// Window mirrors the cull semantics exactly:
		//   bottom = first note NOT yet despawned (pos - duration - notePos
		//            <= despawnDist  <=>  notePos >= songPos - despawnDist)
		//   top    = first note OUTSIDE spawn range (notePos - songPos
		//            >= spawnDist  <=>  notePos > songPos + spawnDist)
		// The old `songPos - spawnDist` top bound was an INVERTED offset
		// that made top <= bottom on every reset, leaving the window
		// empty until the next update's cull loops healed it.
		var minPos:Float = songPos - despawnDist;
		var maxPos:Float = songPos + spawnDist;

		// SEGMENT-DIRECTED BOUNDS (seconds), not a global id search: the
		// old lowerBound/upperBound here probed GLOBAL ids, so each of
		// the ~2 x log2(n) probes could decode a whole cold FVC5 segment.
		// That was the 220-310 ms editor add/remove hitch on the
		// 2.36M-note chart: the edit itself is O(1)-ish, but its window
		// reset decoded segments scattered across the whole file. The
		// native bounds route through the unit directory first, so at
		// most ONE unit decodes (the playhead's, already warm).
		var newBottom = File.lowerBoundPos(MetaNote.floatToMetaNotePosition(minPos));
		var newTop = File.upperBoundPos(MetaNote.floatToMetaNotePosition(maxPos));

		// v3.8.7: recycle the old window's slot bindings (see
		// NotePool.recycleWindowRange). Must run BEFORE the window edges
		// take their new values — the strip is measured from the OLD
		// window, and a structural edit inside the window shifts
		// in-window indexes without moving the edges at all.
		if (notePoolNeedsEdgeRecycle) {
			notePoolNeedsEdgeRecycle = false;
			// F4: recycle the UNION of the old window and the minBottom
			// cursor — bindings parked between minBottom and bottom (the
			// processNotes iteration start) were missed by the plain
			// [bottom, top) strip and stayed rooting stale MetaNotes.
			var lo = bottom;
			var hi = top;
			if (minBottom != -1 && minBottom < lo)
				lo = minBottom;
			parent.notePool.recycleWindowRange(lo, hi);
		}

		minBottom = File.lowerBoundPos(MetaNote.floatToMetaNotePosition(songPos + pushToOffset));

		bottom = newBottom;
		top = newTop;

		// bottom/top are EXCLUSIVE window ends — both can legitimately be
		// == len (playhead past the last note). File.getNote(len) would
		// read out of bounds, so null them there instead.
		curBottomNote = bottom < len ? File.getNote(bottom) : null;
		curTopNote = top < len ? File.getNote(top) : null;

		if (resetStrumlinesAfter && !lightReset)
			parent.resetStrumlines();

		// (F7 compaction note: reset() above already emptied and re-based
		// the slot arrays at 0, so there is nothing left to compact here.)
	}
}
