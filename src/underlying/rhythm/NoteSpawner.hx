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
	var ghostHeadPos:Array<Float> = [];
	var ghostHeadType:Array<Int> = [];
	var ghostHeadDur:Array<Float> = [];

	// Notes tighter than 0.1 ms on the SAME lane/type/duration draw on the
	// head note's row, so the render-side ambient-occlusion fold can merge
	// their sprites. Every note still draws and judges on its own index;
	// same-position notes (a stack or chord) are never dropped.
	static var GHOST_WINDOW_SECONDS:Float = 0.0001;

	// Index distance above which an editor position move is a JUMP, not a
	// scroll. Below it the incremental cull walk is the cheaper path;
	// above it the window is re-derived from the native bound queries.
	static var FAST_WINDOW_WALK:Int = 1024;

	// Set by the light reset (onChartMutated) so the binary-search edge
	// recycle runs exactly once per mutation — after the new window is
	// derived, before the edges take effect (v3.8.7).
	var notePoolNeedsEdgeRecycle:Bool = false;

	function update(pos:Float) {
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
		}
		for (l in 0...lanes) {
			ghostHeadPos[l] = -1e9;
			ghostHeadType[l] = -1;
			ghostHeadDur[l] = -1;
		}

		// Flat structure-grouped note loop: each native load builds one block.
		// The header has a 64-byte magic, packed (indexCount, typeCount,
		// laneCount), and startElem/noteCount pairs for leaf index structures,
		// then type and lane parent structures. Each leaf starts with its
		// packed (index, type, lane) kind word followed by float64 commands:
		// a positive position is a tap, a negative first element marks a
		// following duration whose sign carries the original position sign.
		// Tied positions use an optional bit-packed original-order array.
		// Seed prediction from the first (index, type, lane), then forecast
		// the next spawn triple from the 4-note pattern ring and only pack
		// kind on a miss.
		var predIdx = 0;
		var predType = 0;
		var predLane = 0;
		var predKind:Int64 = 0;
		var pIdx0 = 0, pIdx1 = 0, pIdx2 = 0, pIdx3 = 0;
		var pType0 = 0, pType1 = 0, pType2 = 0, pType3 = 0;
		var pLane0 = 0, pLane1 = 0, pLane2 = 0, pLane3 = 0;
		var pKind0:Int64 = 0, pKind1:Int64 = 0, pKind2:Int64 = 0, pKind3:Int64 = 0;
		var ri = 0;
		var seeded = false;
		var chunkSize = 65536;
#if cpp
		var lStartElem:Array<Int> = [];
		var lElem:Array<Int> = [];
		var lRemain:Array<Int> = [];
		var lDone:Array<Int> = [];
		var lOrderBase:Array<Int> = [];
		var lIdx:Array<Int> = [];
		var lType:Array<Int> = [];
		var lLane:Array<Int> = [];
		var lPos:Array<Float> = [];
		var lDur:Array<Float> = [];
		var lRel:Array<Int> = [];
		var basePtr:cpp.Pointer<Float> = null;
		var orderPtr:cpp.Pointer<cpp.UInt8> = null;
		var orderBits = 0;
		var leafCount = 0;
		function decodeLeaf(j:Int):Void {
			var er = lElem[j];
			var rawPos:Float = untyped __cpp__('noteSoaElemDouble({0}, (uint64_t)({1}))', basePtr, er);
			var hasDur = untyped __cpp__('(({0} < 0.0) || (({0} == 0.0) && (1.0 / ({0}) < 0.0)))', rawPos);
			var pp = hasDur ? -rawPos : rawPos;
			var dd = 0.0;
			if (hasDur) {
				var rawDur:Float = untyped __cpp__('noteSoaElemDouble({0}, (uint64_t)({1}))', basePtr, er + 1);
				var durNeg = untyped __cpp__('(({0} < 0.0) || (({0} == 0.0) && (1.0 / ({0}) < 0.0)))', rawDur);
				if (durNeg) {
					pp = -pp;
					dd = -rawDur;
				} else
					dd = rawDur;
				lElem[j] = er + 2;
			} else
				lElem[j] = er + 1;
			lPos[j] = pp;
			lDur[j] = dd;
		}
		function leafRelAt(j:Int, dn:Int):Int {
			if (orderBits <= 0)
				return 0;
			return untyped __cpp__('(int)noteSoaReadBits({0}, (uint64_t)({1}) * {2}, {3})', orderPtr, lOrderBase[j] + dn, orderBits, orderBits);
		}
#end

		while (i < top) {
			if (lanes == 0)
				break;
			var remaining = top - i;
			var req:Int64 = remaining > chunkSize ? Int64.ofInt(chunkSize) : remaining;
			var got:Int64 = 0;
#if cpp
			got = ChartSoaExtern.prepare(i, req, true);
#end
			var useSoa = got > 0;
			var cnt = Int64.toInt(req);
#if cpp
			if (useSoa) {
				basePtr = ChartSoaExtern.flatArr();
				leafCount = ChartSoaExtern.indexCount();
				orderBits = ChartSoaExtern.orderBits();
				if (orderBits > 0)
					orderPtr = ChartSoaExtern.orderBytes();
				cnt = Int64.toInt(got);
				lStartElem.resize(leafCount);
				lElem.resize(leafCount);
				lRemain.resize(leafCount);
				lDone.resize(leafCount);
				lOrderBase.resize(leafCount);
				lIdx.resize(leafCount);
				lType.resize(leafCount);
				lLane.resize(leafCount);
				lPos.resize(leafCount);
				lDur.resize(leafCount);
				lRel.resize(leafCount);
				var ob = 0;
				for (j in 0...leafCount) {
					var se:Int = untyped __cpp__('(int)noteSoaDirStartElem({0}, (uint64_t)({1}))', basePtr, j);
					var ln:Int = untyped __cpp__('(int)noteSoaDirLen({0}, (uint64_t)({1}))', basePtr, j);
					lStartElem[j] = se;
					lElem[j] = se + 1;
					lRemain[j] = ln;
					lDone[j] = 0;
					lOrderBase[j] = ob;
					ob += ln;
					lIdx[j] = untyped __cpp__('(int)noteSoaKindIdx({0}, (uint64_t)({1}))', basePtr, se);
					lType[j] = untyped __cpp__('(int)noteSoaKindType({0}, (uint64_t)({1}))', basePtr, se);
					lLane[j] = untyped __cpp__('(int)noteSoaKindLane({0}, (uint64_t)({1}))', basePtr, se);
				}
				for (j in 0...leafCount) {
					decodeLeaf(j);
					lRel[j] = leafRelAt(j, 0);
				}
			}
#end
			for (k in 0...cnt) {
				var ai = 0, at = 0, al = 0;
				var ak:Int64 = 0;
				var gi = i + k;
				var soaPos = 0.0;
				var soaDur = 0.0;
#if cpp
				if (useSoa) {
					var best = -1;
					var bestPos = 0.0;
					var bestRel = 0;
					for (j in 0...leafCount) {
						if (lRemain[j] > 0) {
							var p = lPos[j];
							var r = lRel[j];
							if (best < 0 || p < bestPos || (p == bestPos && orderBits > 0 && r < bestRel)) {
								best = j;
								bestPos = p;
								bestRel = r;
							}
						}
					}
					if (best >= 0) {
						soaPos = lPos[best];
						soaDur = lDur[best];
						ai = lIdx[best];
						at = lType[best];
						al = lLane[best];
						ak = (Int64.ofInt(ai) << MetaNote.IDX_SHIFT)
							| (Int64.ofInt(at & 0xFFFFFF) << MetaNote.TYPE_SHIFT)
							| Int64.ofInt(al & 0xFF);
						var rel = orderBits > 0 ? lRel[best] : k;
						gi = i + rel;
						lRemain[best]--;
						if (lRemain[best] > 0) {
							lDone[best]++;
							decodeLeaf(best);
							lRel[best] = leafRelAt(best, lDone[best]);
						} else {
							lPos[best] = 1e300;
						}
					}
				}
#end
				var bound = parent.notePool.peekNote(gi);
				if (bound != null) {
					cmd.setFields(bound.position, bound.duration, bound.kindWord);
					ai = cmd.index; at = cmd.type; al = cmd.lane; ak = cmd.kind;
				} else {
#if cpp
					if (useSoa) {
						if (ai == predIdx && at == predType && al == predLane)
							ak = predKind;
						cmd.position = soaPos;
						cmd.renderPosition = soaPos;
						cmd.duration = soaDur;
						cmd.kind = ak;
						cmd.index = ai;
						cmd.type = at;
						cmd.lane = al;
					} else
#end
					{
						File.readCmd(gi, cmd);
						ai = cmd.index; at = cmd.type; al = cmd.lane; ak = cmd.kind;
					}
				}
				if (!seeded) {
					predIdx = ai; predType = at; predLane = al; predKind = ak;
					pIdx0 = ai; pIdx1 = ai; pIdx2 = ai; pIdx3 = ai;
					pType0 = at; pType1 = at; pType2 = at; pType3 = at;
					pLane0 = al; pLane1 = al; pLane2 = al; pLane3 = al;
					pKind0 = ak; pKind1 = ak; pKind2 = ak; pKind3 = ak;
					seeded = true;
				}
				if (ri == 0) {
					pIdx0 = ai; pType0 = at; pLane0 = al; pKind0 = ak; ri = 1;
					predIdx = pIdx1; predType = pType1; predLane = pLane1; predKind = pKind1;
				} else if (ri == 1) {
					pIdx1 = ai; pType1 = at; pLane1 = al; pKind1 = ak; ri = 2;
					predIdx = pIdx2; predType = pType2; predLane = pLane2; predKind = pKind2;
				} else if (ri == 2) {
					pIdx2 = ai; pType2 = at; pLane2 = al; pKind2 = ak; ri = 3;
					predIdx = pIdx3; predType = pType3; predLane = pLane3; predKind = pKind3;
				} else {
					pIdx3 = ai; pType3 = at; pLane3 = al; pKind3 = ak; ri = 0;
					predIdx = pIdx0; predType = pType0; predLane = pLane0; predKind = pKind0;
				}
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
				parent.drawNote(pos, cmd, diff, gi);
			}
			i += (useSoa ? got : req);
		}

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

#if cpp
extern class ChartSoaExtern {
	@:native("chartSoaPrepare") static function prepare(start:Int64, count:Int64, includeDuration:Bool):Int64;
	@:native("chartSoaFlat") static function flatArr():cpp.Pointer<Float>;
	@:native("chartSoaIndexCount") static function indexCount():Int;
	@:native("chartSoaOrderBits") static function orderBits():Int;
	@:native("chartSoaOrderBytes") static function orderBytes():cpp.Pointer<cpp.UInt8>;
}
#end
