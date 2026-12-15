package underlying.rhythm;

import underlying.rhythm.NoteVB.VirtualNote;
import underlying.rhythm.NoteVB.VirtualSustain;
import underlying.rhythm.NoteMovementLUT;

/**
 * This is where notes and strumlines render in accordance to the note spawner.
 * @since Development
 */
@:publicFields
class NoteSystem {
	static var sustainProg(default, null):CustomProgram;
	static var sustainsBuf(default, null):Buffer<Sustain>;

	static var notesProg(default, null):CustomProgram;
	static var notesBuf(default, null):Buffer<Note>;

	static var STRUMLINE_X_OFFSET = 50;
	static var STRUMLINE_Y_OFFSET = 50;
	static var STRUMLINE_Y_OFFSET_DOWNSCROLL = 150;

	static var SUSTAIN_TAIL = 20;
	static var SUSTAIN_TAIL_END = 25;

	static var NOTE_HOLD_THRESHOLD = 17;
	static var NOTE_HOLD_THRESHOLD_SUSTAIN = 18;

	// === Dynamic hold-threshold tuning ===
	// Absolute floor for the dynamic threshold so the confirm window is never
	// reduced to zero (which would cause the receptor to never visibly "press").
	static var NOTE_HOLD_THRESHOLD_MIN = 4;
	// Safety buffer (ms) reserved between the end of this note's hold and the
	// arrival of the next same-receptor note, so the receptor has time to
	// visually reset (return to idle) before being pressed again.
	static var NOTE_HOLD_RESET_BUFFER = 5;
	// Multiplier on `baseThreshold` used to define what counts as "far enough
	// in time" that no shortening is needed. At and beyond this gap the dynamic
	// threshold equals the base threshold.
	static var NOTE_HOLD_TIME_FAR_FACTOR = 4.0;

	// ==================================================================
	// Lane (strumline) resolution.
	//
	// The v2 note format stores the strumline ON every note (the 6-bit
	// lane field) — placement writes it (the hovered strumline, or the
	// transpiler from the source chart's side) and every draw/judge/
	// spawn/editor site reads it back. The type→strumline routing
	// table that used to sit here is GONE: the notetype is now purely
	// a skin/behavior id (typeToHandle), freely adjustable without
	// affecting which strumline a note belongs to.
	// ==================================================================

	/**
		Clamps a STORED lane (the v2 note format's 6-bit strumline field)
		into the available strumlines. The lane on a note is already a
		strumline id; this only guards against a stale lane written when
		more strumlines existed.
	**/
	static function clampLane(lane:Int, strumlineCount:Int):Int {
		if (lane < 0)
			return 0;
		if (strumlineCount <= 1)
			return 0;
		if (lane >= strumlineCount)
			return strumlineCount - 1;
		return lane;
	}

	static function init() {
		if (NoteskinManager.textureCache == null) {
			NoteskinManager.init();
		}

		typeToHandle = [for (_ in 0...1 << 8) NoteskinManager.get("default")];
		// trace(typeToHandle);
		var handle = typeToHandle[0];

		handle.loadTexture();

		if (notesBuf == null) {
			// Add-only buffer: it grows by 256 when full and NEVER shrinks.
			// Elements join through NotePool.acquireNote ONCE and stay in
			// the buffer for the pool's lifetime (the unused tail is parked
			// off-screen, not removed); a shrink/re-grow would realloc the
			// GL buffer and re-upload it — the stutter this avoids. A song
			// change clears the buffer once through NotePool.reset/dispose.
			notesBuf = new Buffer<Note>(256, 256, false);
		}

		if (notesProg == null) {
			notesProg = new CustomProgram(notesBuf);
			Note.init(notesProg);
			handle.setProgramsTexture(notesProg);
			handle.setProgramsNoteShader(notesProg);
		}

		if (sustainsBuf == null) {
			// Same add-only policy as the note buffer.
			sustainsBuf = new Buffer<Sustain>(256, 256, false);
		}

		if (sustainProg == null) {
			sustainProg = new CustomProgram(sustainsBuf);
			Sustain.init(sustainProg);
			handle.setProgramsTexture(sustainProg);
			handle.setProgramsSustainShader(sustainProg);
		}
	}

	var strumlines(default, null):Array<Strumline>;
	var noteSpawner(default, null):NoteSpawner;
	var noteMovement(default, null):NoteMovementSystem;
	var notePool(default, null):NotePool;
	var virtualNoteBuffer(default, null):NoteVB;

	/**
	 * Per-lane movement LUTs: movementLUTs[strumline][receptor_index].
	 * In linear mode (no note formula) every receptor of a strumline
	 * points at the SAME LUT — only the formula mode needs per-receptor
	 * tables.
	 */
	var movementLUTs(default, null):Array<Array<NoteMovementLUT>>;

	static var typeToHandle:Array<NoteskinHandle> = [];

	var parent(default, null):PlayField;

	function new(parent:PlayField) {
		this.parent = parent;

		var display = parent.display;

		display.addProgram(sustainProg);
		display.addProgram(notesProg);

		strumlines = [];

		var inputSystem = parent.inputSystem;
		var mania = Chart.header.mania;

		// v3.7: the count is the Main.STRUMLINE_COUNT global, NOT a
		// hardcoded 2 — the editor's paste lane-wrap reads the same
		// global, so a different strumline setup is a one-line change in
		// Main. The X layout divides the screen width by the count
		// (i / count), which for the default 2 is exactly the old
		// i * 0.5 spacing; the LAST strumline stays the player's.
		var strumlineCount = Main.STRUMLINE_COUNT;
		for (i in 0...strumlineCount) {
			var strumline = new Strumline(STRUMLINE_X_OFFSET + Std.int(Main.INITIAL_WIDTH * (i / strumlineCount)),
				parent.downScroll ? Main.INITIAL_HEIGHT - STRUMLINE_Y_OFFSET_DOWNSCROLL : STRUMLINE_Y_OFFSET, typeToHandle[i], 0, 0, mania, this);
			strumline.playable = i == strumlineCount - 1;
			strumline.applyNoteskinProperties(typeToHandle[i], mania - 1);
			strumlines.push(strumline);
		}

		// Column axis = the widest strumline's receptor count. The render
		// loops never walk past `strumline.receptors.length`, so buckets
		// beyond that could never draw. This used to allocate the full
		// 1 << 10 axis per strumline (thousands of empty arrays); a note
		// with a larger index was already dropped by the same bound in
		// the render loop.
		var columns = 1;
		for (strumline in strumlines) {
			if (strumline.receptors.length > columns)
				columns = strumline.receptors.length;
		}
		virtualNoteBuffer = new NoteVB(strumlines.length, columns);

		// Build movement LUTs — one per (strumline, receptor lane).
		// Replaces per-note Math.cos/Math.sin with precomputed offset lookups.
		// If a NoteMovementInterp formula is active, the full formula output
		// (position, scale, sustainRot, scrollMultiplier) is baked in.
		movementLUTs = [];
		rebuildMovementLUTs();

		notePool = new NotePool(this);
		noteSpawner = new NoteSpawner(this);
		noteMovement = new NoteMovementSystem(this);

		// Add receptor notes to the buffer once — they are persistent
		// and never cleared during normal rendering.
		for (strumline in strumlines) {
			for (receptor in strumline.receptors) {
				notesBuf.addElement(receptor.note);
			}
		}

		setScrollSpeed(Chart.header.speed);

		update(parent.songPosition);
	}

	var movingBackward(default, null):Bool = false;
	private var _stableLastPos:Float;

	function update(pos:Float) {
		movingBackward = pos < _stableLastPos;
		_stableLastPos = pos;

		// EDITOR IDLE SKIP (see renderNotes): the playhead did not move and
		// nothing changed, so this pass would re-read and re-draw exactly the
		// same notes. That pass IS the dense-window cost — one chart read per
		// visible note per frame — paid while the user is only LOOKING at a
		// dense section. Gameplay never skips: judgement and receptor state
		// advance with the clock, not with the window.
		if (parent.playfieldEditorMode && !_renderDirty && pos == _lastDataPos) {
			// A still frame is the one safe place for a sprite-buffer
			// rebuild (see NotePool.applyPendingGrowth): it costs one GL
			// reallocation, and here nothing is moving to be stuttered.
			if (notePool != null)
				notePool.applyPendingGrowth();
			return;
		}

		// THIS pass owns _renderDirty: it is the pass that reads the chart,
		// so it is the pass that consumes "the chart changed". Clearing the
		// flag in renderNotes instead let a render that ran between the
		// mutation and the next update() swallow it: the buffer kept the
		// OLD notes, the next update() saw a clean flag at the same
		// position and skipped, and the edit stayed invisible until some
		// later edit set the flag again (the "redo does not show up" bug).
		virtualNoteBuffer.clear();

		if (noteSpawner != null)
			noteSpawner.update(pos);

		// Cleared only AFTER the pass that reads the chart: an exception
		// above leaves the flag set, so the next frame retries instead of
		// freezing the old notes on screen.
		_lastDataPos = pos;
		_renderDirty = false;
		// The buffer now holds this position's notes: the render pass must
		// emit them even if the playhead did not move.
		_bufferDirty = true;

		Sys.println('${notesBuf.length}, ${noteSpawner.top}, ${noteSpawner.bottom}');
	}

	function onSongPositionJump(pos:Float, pushToOffset:Float = 0) {
		_stableLastPos = pos;
		resetStrumlines();

		if (noteSpawner != null) {
			// false: resetStrumlines() above already ran this edit's reset —
			// the spawner must not repeat it (LUT rebuild + GPU flush x2).
			noteSpawner.resetNotes(pos, pushToOffset, false);
		}
	}

	/**
	 * A chart MUTATION (editor add/remove/replace/undo/paste), as opposed
	 * to a position jump: the playhead does NOT move and nothing about the
	 * strumlines changed. The edit's only render-side effect is that the
	 * store re-sorted, which invalidated the window's global indexes —
	 * so only the window is re-derived here (binary search, O(log n)).
	 *
	 * Everything a real jump pays for is provably redundant here:
	 *   - resetStrumlines() — rebuilds movement LUTs (per lane x 4097
	 *     entries) from scrollDirection/speed/formula inputs that the
	 *     edit did not touch;
	 *   - notePool.reset() — notesBuf.clear() + receptor re-add, then a
	 *     next-frame re-acquire and CPU→GPU re-upload of every visible
	 *     note, when the pool already reconciles itself each frame via
	 *     beginFrame/endFrame;
	 *   - per-strumline notesBuf.update() flushes and per-receptor
	 *     ReceptorTimer allocations during that reset.
	 *
	 * The render pool self-heals exactly like the frozen seek path
	 * (PlayFieldEditorMode.seekTo, frozen branch): notes slide in and
	 * out of the window with no teardown at all.
	 */
	function onChartMutated(pos:Float) {
		_stableLastPos = pos;
		// The store re-sorted: the window's notes are different now even
		// though the playhead did not move.
		markRenderDirty();

		// The edit may have ERASED notes the render buffer still holds
		// refs to (a remove/undo). The next update() would clear() first
		// anyway, but between this edit and that update the buffer is
		// walkable — and a stale ref into erased store memory is exactly
		// the class of bug the clear-before-walk rule exists for. One
		// O(touched) pass, not the O(lanes x 1024) full scan.
		virtualNoteBuffer.clear();

		if (noteSpawner != null)
			noteSpawner.resetNotes(pos, 0, false, true);
	}

	private function refreshRendering(noteTime:Float) {
		// Receptors are persistent in the buffer — just update animations.
		// Pooled spawned notes are managed by notePool.beginFrame/endFrame.

		// Editor mode: receptors never animate at all — nothing ever hits
		// a note there, so no confirm/press/reset timers ever get set.
		var editorRender = parent.playfieldEditorMode;

		for (i in 0...strumlines.length) {
			var strumline = strumlines[i];
			var canMess = !strumline.playable || RenderingMode.enabled || parent.botplay;
			for (j in 0...strumline.receptors.length) {
				var receptor = strumline.receptors[j];
				var rec = receptor.note;
				if (parent.botplay)
					canMess = true;
				if (canMess && !editorRender) {
					receptor.updateAnimation(noteTime);
				}
			}
		}
	}

	function renderNotes(pos:Float) {
		// EDITOR IDLE SKIP: a frozen editor frame at the SAME position is
		// byte-for-byte what the last frame already put on the GPU — the
		// acquire pass and the full-buffer upload would rewrite identical
		// values. Nothing else moves a note in the editor (receptors never
		// animate there), so the frame is skipped until the DATA pass refills
		// the buffer (update() sets _bufferDirty) or the position changes.
		// Gameplay never takes this path: receptor animations and judgement
		// write outside the pool and must reach the GPU every frame.
		if (parent.playfieldEditorMode && !_bufferDirty && pos == _lastRenderPos)
			return;
		_lastRenderPos = pos;
		_bufferDirty = false;

		// Editor mode always uses its own songPosition (startedCountdown is
		// false there); the latency split below is the vanilla gameplay path.
		var t = parent.playfieldEditorMode ? parent.songPosition : (parent.startedCountdown ? parent.noteTime : parent.songPosition);
		notePool.beginFrame();
		refreshRendering(t);

		// F1: the acquire loops must not leave the pool's frame counters
		// desynced when an exception escapes mid-loop (a malformed chart
		// entry, a full buffer, a null ref). endFrame() is exception-safe
		// and re-bases the counters to wherever the loops got to, so the
		// next frame starts consistent. The error is logged, not swallowed
		// — silent catches are how the original leak hid.
		try {
			renderVirtualNotes(pos);
			renderVirtualSustains(pos);
		} catch (e) {
			trace('NoteSystem render error: $e');
		}
		notePool.endFrame();

		// Pooled elements had their @set("properties") fields modified in-place.
		// Flush all pending CPU→GPU changes so the new positions/alphas/etc.
		// actually take effect this frame.
		// F8 REVERT (user request): update() runs EVERY frame again. The
		// dirty-gating skipped the blanket re-upload on frames where no
		// pooled note/sustain was acquired — but receptor state writes
		// (press/confirm/reset via updateAnimation) happen OUTSIDE the
		// pool's acquire path, so on receptors-only frames the flags
		// stayed false and receptor animations never reached the GPU.
		// peote's Buffer.update() rewrites the byte range of ALL contained
		// elements from offset 0 — one full-buffer SubData per frame is
		// the price of the blanket flush; correctness wins.
		try
			notesBuf.update()
		catch (e) {
			trace('notesBuf.update failed: $e');
		}
		try
			sustainsBuf.update()
		catch (e) {
			trace('sustainsBuf.update failed: $e');
		}
	}

	// ==================================================================
	// RENDER BLOCK + AMBIENT NOTE OCCLUSION
	//
	// Note behavior (processNotes) and rendering are decoupled: the
	// behavior pass counts and judges EVERY note on its own timing, and
	// the ambient occlusion — the overlap folding that merges notes
	// rendering on the same pixel row into one sprite — lives HERE, in
	// this render block, purely visually. Consecutive VirtualNotes of
	// one (lane, index) column on the same linear scroll row
	// (Math.floor of the note's scroll diff — the exact criterion the
	// old spawn-pass merge used, independent of the LUT and of Std.int
	// truncation, so PAST notes fold as tightly as upcoming ones) with
	// the same VISIBLE result — same noteskin handle and same duration,
	// which is what the pixels depend on — fold into the first one's
	// sprite: the head accumulates a fold count as occlusion shading (a
	// missed member dims with its own miss alpha) and every folded note
	// skips its own pooled element — the sprite-count win the AO look was
	// built for. Notetype ids are NOT compared: they all map into the same
	// handle by default, so a raw-id compare drew duplicate sprites for
	// notes that are pixel-identical.
	// Gameplay is untouched by the folding: each folded note still
	// judges, hits, misses and counts on its own timing, so combo
	// counting stays 100% accurate.
	// ==================================================================
	// ==================================================================
	// Render-side fold scratch (see renderVirtualNotes/renderVirtualSustains)
	// One fixed list of heads for the CURRENT scroll row, reused every
	// frame, so the fold allocates nothing. Rows never go backwards inside
	// a column, so only the current row can receive a fold.
	// ==================================================================
	static var AO_MAX_HEADS:Int = 8;
	var aoHeadVirtual:Array<VirtualNote> = null;
	var aoHeadNote:Array<Note> = null;
	var aoHeadHandle:Array<NoteskinHandle> = null;
	var aoHeadDuration:Array<Float> = null;
	var aoSusHeadHandle:Array<NoteskinHandle> = null;
	var aoSusHeadDuration:Array<Float> = null;

	inline function ensureAoScratch() {
		if (aoHeadVirtual != null)
			return;
		aoHeadVirtual = [];
		aoHeadNote = [];
		aoHeadHandle = [];
		aoHeadDuration = [];
		aoSusHeadHandle = [];
		aoSusHeadDuration = [];
		for (_ in 0...AO_MAX_HEADS) {
			aoHeadVirtual.push(null);
			aoHeadNote.push(null);
			aoHeadHandle.push(null);
			aoHeadDuration.push(0.0);
			aoSusHeadHandle.push(null);
			aoSusHeadDuration.push(0.0);
		}
	}

	function renderVirtualNotes(pos:Float) {
		ensureAoScratch();
		var downScroll = parent.downScroll;
		var scrollSpeed = _cachedScrollSpeed;
		var virtualNotes = virtualNoteBuffer.notes;
		for (i in 0...virtualNotes.length) {
			var lane = virtualNotes[i];
			var strumline = strumlines[i];
			var maxReceptor = strumline.receptors.length;
			for (j in 0...Std.int(Math.min(lane.length, maxReceptor))) {
				var index = lane[j];
				var length = virtualNoteBuffer.noteLength[i][j];
				if (length == 0)
					continue;
				var receptor = strumline.receptors[j];
				var strumReceptor = receptor.note;

				// Lane-constant values hoisted from inner loop
				var mania = strumline.length;
				var baseScrollDir = strumReceptor.scrollDirection;
				if (downScroll)
					baseScrollDir += 180;

				// AO group state for this column's walk (slot order is
				// chart order, so consecutive slots are consecutive notes
				// of the column and their scroll rows never go backwards).
				//
				// One head per VISIBLE RESULT on the row, not one head for
				// the whole column: the identity of a sprite is the noteskin
				// HANDLE plus the duration, because every notetype id maps
				// into that handle (typeToHandle). Comparing notetype ids
				// kept every note of a different id unfolded even when it
				// drew the exact same pixels on the exact same row.
				var headRow:Float = -1e30; // row the heads below belong to
				var headCount:Int = 0; // heads recorded for that row
				var noteToHitIdx = receptor.noteToHit_index;
				var hitSprite:Note = null;

				var k = 0;
				while (k < length) {
					var virtualNote:VirtualNote = index[k];
					k++;
					if (virtualNote == null)
						continue;

					var row = Math.floor((MetaNote.metaNotePositionToSongTime(virtualNote.renderPos) - pos) * scrollSpeed);
					// A new row starts a fresh head list.
					if (row != headRow) {
						headRow = row;
						headCount = 0;
					}

					var handle = typeToHandle[virtualNote.ref.type];
					var duration = virtualNote.ref.duration;

					// Is a sprite with THIS identity already drawn on this row?
					var foldAt = -1;
					var h = 0;
					while (h < headCount) {
						if (aoHeadHandle[h] == handle && aoHeadDuration[h] == duration) {
							foldAt = h;
							break;
						}
						h++;
					}

					// === AMBIENT OCCLUSION (render-side folding) ===
					if (foldAt >= 0) {
						var headVirtual = aoHeadVirtual[foldAt];
						var headNote = aoHeadNote[foldAt];
						// Fold into the head sprite: addedAlpha counts the EXTRA
						// notes, and the shader turns that into the overlap
						// illusion (one stacked layer per folded note).
						// The head keeps its own base color alpha (1.0 normal,
						// 0.5 missed), so the group alpha is one consistent
						// function of the head state and the overlap count.
						headVirtual.addedAlpha += 1.0;
						headVirtual.notesInOne++;
						if (headNote != null)
							headNote.addedAlpha = headVirtual.addedAlpha;
						// A folded note can still be the receptor's
						// noteToHit (the earliest un-judged note) — its
						// visual IS the head sprite.
						if (noteToHitIdx == virtualNote.globalIndex)
							hitSprite = headNote;
						continue;
					}

					// More distinct sprites on this row than the scratch list
					// holds: draw this one, but do not register it as a head.
					var register = headCount < AO_MAX_HEADS;
					var note = notePool.acquireNote();
					// A head starts with zero folded notes. Without this, an
					// element that was a head with folds last frame but has no
					// folds this frame keeps the stale count (and brightness).
					note.addedAlpha = 0;

					// F15/F23: texSlot is gone from the elements (slotless
					// textures) — the handle compare alone is the change
					// detection now. NoteskinManager.registerTexture only
					// ever APPENDS to textureCache (a handle's texUnit is
					// immutable for the process lifetime, see its
					// disposeSkin comment), so this cannot miss a switch.
					if (note.handle != handle)
						note.setHandle(handle);
					note.x = virtualNote.Sx;
					note.y = virtualNote.Sy;
					note.scale = virtualNote.scale;
					note.initialAlpha = virtualNote.initialAlpha;

					note.mania_for_clipruntimehelper = mania;
					note.diff = -virtualNote.diff;
					note.scrollDirection = baseScrollDir;

					note.changeID(j);
					note.toNote();

					if (register) {
						aoHeadVirtual[headCount] = virtualNote;
						aoHeadNote[headCount] = note;
						aoHeadHandle[headCount] = handle;
						aoHeadDuration[headCount] = duration;
						headCount++;
					}
					if (noteToHitIdx == virtualNote.globalIndex)
						hitSprite = note;
				}
				// F9: cache the generation this sprite was acquired under.
				// Strumline.press() compares it against notePool.noteGeneration
				// before writing to the sprite — after a pool reset the same
				// OBJECT can serve a different note, and only the generation
				// proves otherwise.
				receptor.noteToHit_sprite = hitSprite;
				receptor.noteToHit_spriteGen = (hitSprite != null) ? notePool.noteGeneration : -1;
			}
		}
	}

	function renderVirtualSustains(pos:Float) {
		ensureAoScratch();
		var downScroll = parent.downScroll;
		var scrollSpeed = _cachedScrollSpeed;
		var virtualSustains = virtualNoteBuffer.sustains;
		for (i in 0...virtualSustains.length) {
			var lane = virtualSustains[i];
			var strumline = strumlines[i];
			var maxReceptor = strumline.receptors.length;
			for (j in 0...Std.int(Math.min(lane.length, maxReceptor))) {
				var index = lane[j];
				var length = virtualNoteBuffer.sustainLength[i][j];
				var receptor = strumline.receptors[j];
				var strumReceptor = receptor.note;

				// Lane-constant values hoisted from inner loop
				var mania = strumline.length;
				var baseScrollDir = strumReceptor.scrollDirection;
				var baseRot = baseScrollDir;
				if (downScroll) {
					baseRot += 180;
					baseScrollDir += 180;
				}

				// AO group state for this column's walk — same rule as the
				// note fold: one head per visible result on the row, keyed by
				// noteskin handle and duration.
				var headRow:Float = -1e30;
				var headCount:Int = 0;

				for (k in 0...length) {
					var virtualSustain:VirtualSustain = index[k];
					if (virtualSustain == null)
						continue;

					var row = Math.floor((MetaNote.metaNotePositionToSongTime(virtualSustain.ref.renderPos) - pos) * scrollSpeed);
					if (row != headRow) {
						headRow = row;
						headCount = 0;
					}

					var handle = typeToHandle[virtualSustain.ref.ref.type];
					var duration = virtualSustain.ref.ref.duration;

					// === AMBIENT OCCLUSION (render-side folding) ===
					// Identical trails: same scroll row, same noteskin handle
					// and same duration render the exact same sustain — fold
					// them into the one already drawn. (The behavior pass
					// counts and judges each of these notes separately;
					// only the duplicated pixels fold away.)
					var fold = false;
					var h = 0;
					while (h < headCount) {
						if (aoSusHeadHandle[h] == handle && aoSusHeadDuration[h] == duration) {
							fold = true;
							break;
						}
						h++;
					}
					if (fold)
						continue;

					var register = headCount < AO_MAX_HEADS;
					var sustain = notePool.acquireSustain();

					// F23: same as notes — texSlot is gone, handle compare only.
					if (sustain.handle != handle)
						sustain.setHandle(handle);
					sustain.x = virtualSustain.Sx;
					sustain.y = virtualSustain.Sy;
					sustain.w = virtualSustain.w;
					sustain.speed = virtualSustain.speed;
					sustain.scale = virtualSustain.scale;

					sustain.mania_for_clipruntimehelper = mania;
					sustain.length = virtualSustain.length;
					sustain.c.aF = virtualSustain.alpha;
					sustain.c.luminanceF = virtualSustain.alpha;
					sustain.diff = -virtualSustain.diff;
					sustain.scrollDirection = baseScrollDir;
					sustain.r = baseRot;
					sustain.changeID(j);
					if (register) {
						aoSusHeadHandle[headCount] = handle;
						aoSusHeadDuration[headCount] = duration;
						headCount++;
					}
				}
			}
		}
	}

	/**
	 * Computes a dynamic note hold threshold based on:
	 *   1. How close the next note is in time (time proximity)
	 *   2. How close the next note's index (lane) is to the current note's index (index proximity)
	 *
	 * The base threshold is shortened when BOTH factors are high — i.e. when the
	 * next note is about to arrive soon AND it lives on a nearby lane. This lets
	 * the receptor visually reset (return to idle) before being pressed again,
	 * instead of holding the "confirm" pose across the gap.
	 *
	 * Rules:
	 *   - If there is no next note, the base threshold is returned unchanged.
	 *   - For sustain notes, the receptor is already held for `sustainDuration`
	 *     ms, so the available time for the post-sustain hold is
	 *     `timeGap - sustainDuration`. If that is non-positive (overlap/chord),
	 *     the minimum threshold is returned.
	 *   - `timeProximity` maps `availableTime` from `[0, baseThreshold * FAR_FACTOR]`
	 *     onto `[1, 0]`. Beyond that range, time proximity is 0 (no shortening).
	 *   - `indexProximity = 1 / (1 + |Δindex|)`: 1.0 same lane, 0.5 adjacent, 0.33
	 *     two-away, etc.
	 *   - The combined `proximity = timeProximity * indexProximity` interpolates
	 *     the threshold between `baseThreshold` and `NOTE_HOLD_THRESHOLD_MIN`.
	 *   - A hard cap is applied based on the next note on the SAME LANE (scanning 
	 *     forward past any interleaved notes): the threshold can never exceed
	 *     `availableTime - NOTE_HOLD_RESET_BUFFER`, guaranteeing the receptor
	 *     has time to reset before the next press.
	 *
	 * @param currentNote      The note currently being processed
	 * @param _id              Global index of `currentNote` in the `File` array
	 * @param baseThreshold    The default threshold that would be used statically
	 *                         (`NOTE_HOLD_THRESHOLD` or `NOTE_HOLD_THRESHOLD_SUSTAIN`)
	 * @param sustainDuration  Duration (ms) of the sustain, if this is a sustain
	 *                         note; otherwise 0.
	 * @return                 Dynamic threshold in ms.
	 */
	function computeDynamicHoldThreshold(currentNote:MetaNote, _id:Int64, baseThreshold:Float, sustainDuration:Float = 0):Float {
		var len = File.getLength();
		var nextId = _id + 1;

		// No next note — nothing to scale against, use the full base threshold.
		if (nextId >= len)
			return baseThreshold;

		File.readCmd(nextId, scanCmd);

		// Time gap (ms) between the start of this note and the start of the next.
		var timeGapMs = MetaNote.metaNotePositionToSongTime(scanCmd.position)
			- MetaNote.metaNotePositionToSongTime(currentNote.position);

		// For sustain notes, the receptor is held for `sustainDuration` ms first,
		// so the time available for the *post-hold* threshold is reduced.
		var availableTime = timeGapMs - sustainDuration;

		// Chords / overlapping notes — no room to hold; collapse to the minimum.
		if (availableTime <= 0)
			return NOTE_HOLD_THRESHOLD_MIN;

		// === Factor 1: time proximity ===
		// 1.0 = next note is right on top of us, 0.0 = next note is far away.
		var farRef = baseThreshold * NOTE_HOLD_TIME_FAR_FACTOR;
		var timeProximity:Float = Math.max(0.0, 1.0 - (availableTime / farRef));

		// === Factor 2: index proximity ===
		// 1.0 = same lane, 0.5 = adjacent lane, 0.33 = two-away, etc.
		var indexGap = Math.abs(scanCmd.index - currentNote.index);
		var indexProximity:Float = 1.0 / (1.0 + indexGap);

		// Combined proximity — only shorten when both factors are non-trivial.
		var proximity = indexProximity * timeProximity;

		// Interpolate between the base threshold and the minimum.
		var dynamicThreshold = baseThreshold - (baseThreshold - NOTE_HOLD_THRESHOLD_MIN) * proximity;

		// === Hard cap for same-lane successors ===
		// We must scan forward to find the next note on the SAME LANE, because
		// the immediate next note might be on a different lane (e.g. in a jack
		// with interleaved notes). If we only check the immediate next note,
		// the hard cap would be skipped, causing the receptor to hold across
		// the jack and feel like a single long note.
		//
		// We only need to scan notes that arrive within the maximum possible
		// threshold window. Beyond this, the hard cap cannot possibly reduce
		// the dynamicThreshold (since it never exceeds baseThreshold).
		var maxScanGapMs = baseThreshold + sustainDuration + NOTE_HOLD_RESET_BUFFER + 1.0;
		var nextSameLaneId = nextId;
		var foundSameLane = false;
		var sameLaneTimeGap = 0.0;

		while (nextSameLaneId < len) {
			File.readCmd(nextSameLaneId, scanCmd);
			var gapMs = MetaNote.metaNotePositionToSongTime(scanCmd.position)
				- MetaNote.metaNotePositionToSongTime(currentNote.position);

			// Stop scanning if we've passed the window where the cap could matter
			if (gapMs >= maxScanGapMs) {
				break;
			}

			if (scanCmd.index == currentNote.index) {
				foundSameLane = true;
				sameLaneTimeGap = gapMs;
				break;
			}
			nextSameLaneId++;
		}

		if (foundSameLane) {
			var sameLaneAvailableTime = sameLaneTimeGap - sustainDuration;

			if (sameLaneAvailableTime > 0) {
				var maxThreshold = Math.max(NOTE_HOLD_THRESHOLD_MIN, sameLaneAvailableTime - NOTE_HOLD_RESET_BUFFER);
				if (dynamicThreshold > maxThreshold) {
					dynamicThreshold = maxThreshold;
				}
			} else {
				// Overlapping same-lane notes (shouldn't happen, but handle gracefully)
				dynamicThreshold = NOTE_HOLD_THRESHOLD_MIN;
			}
		}

		return dynamicThreshold;
	}

	function findPlayerHitNote(strumline:Strumline, index:Int):Int64 {
		var spawner = noteSpawner;
		if (spawner == null)
			return -1;

		var lane = strumlines.indexOf(strumline);
		if (lane < 0)
			return -1;

		var laneCount = strumlines.length;
		var hitbox = _cachedHitbox;
		// pos is the latency-corrected noteTime (ms) from PlayField.update()
		var posWithLatency = parent.songPosition;
		// The hit window in ms — plain Float bounds around the playhead.
		var late = posWithLatency - hitbox;
		var early = posWithLatency + hitbox;

		// Anchor on the first note at or after the playhead. The native
		// bound query runs the search inside the store: ONE FFI crossing.
		// The old Haxe binary search paid two crossings (kind word +
		// position getter) per probe — about 21 probes on a 2.35M-note
		// chart, on every key press.
		var p = File.lowerBoundPos(MetaNote.floatToMetaNotePosition(posWithLatency));
		// The native search spans the whole chart; clamp it back onto the
		// spawner window the old search was bounded to.
		if (p < spawner.bottom)
			p = spawner.bottom;
		if (p > spawner.top)
			p = spawner.top;
		// If every note is in the past, anchor the backward scan on the last one.
		var bi = p;
		if (bi >= spawner.top)
			bi = Int64.sub(spawner.top, 1);

		var bestId:Int64 = -1;
		var found = false;

		// `nPosMs` is converted once by the caller: the window guard used
		// to read the same note's position through its own FFI pair before
		// this read the whole note, doubling the crossings per scanned
		// note. The far-side check lives here because a loop only breaks
		// on its near side.
		inline function consider(i:Int64, nPosMs:Float) {
			if (nPosMs < late || nPosMs > early)
				return;
			if (scanCmd.index == index && clampLane(scanCmd.lane, laneCount) == lane && !File.getJudgement(i)) {
				// Among hittable notes keep the earliest (smallest position) so a
				// jack progresses in order; once `found`, only a smaller index can
				// replace it.
				if (!found || i < bestId) {
					found = true;
					bestId = i;
				}
			}
		}

		// Backward: notes at or just before the playhead (already somewhat late).
		var i = bi;
		while (i >= spawner.bottom) {
			File.readCmd(i, scanCmd);
			var nPosMs = MetaNote.metaNotePositionToSongTime(scanCmd.position);
			if (nPosMs < late)
				break;
			consider(i, nPosMs);
			i = Int64.sub(i, 1);
		}

		// Forward: upcoming notes within the hit window.
		i = Int64.add(p, 1);
		while (i < spawner.top) {
			File.readCmd(i, scanCmd);
			var nPosMs = MetaNote.metaNotePositionToSongTime(scanCmd.position);
			if (nPosMs > early)
				break;
			consider(i, nPosMs);
			i = Int64.add(i, 1);
		}

		return bestId;
	}

	function drawNote(pos:Float, cmd:MetaNoteCmd, diff:Float, _id:Int64):VirtualNote {
		var index = cmd.index;
		var duration:Float = cmd.duration * MetaNote.MS_PER_SECOND;   // ms
		var position:Float = MetaNote.metaNotePositionToSongTime(cmd.position); // ms (real)
		// The passed diff is the RENDER row (ghost overlap can put a note on
		// its head's row). Judgement keeps the real chart time.
		var judgeDiff:Float = (position - pos) * _cachedScrollSpeed;

		// The lane is STORED on the note (v2 format) — no more deriving
		// it from the notetype routing table at every draw.
		var lane = clampLane(cmd.lane, strumlines.length);

		var strumline = strumlines[lane];
		var receptor = strumline.receptors[index];
		var rec = receptor.note;
		var handle = NoteSystem.typeToHandle[cmd.type];

		var noteSpr = notePool.getNote(index, cmd, _id);
		if (noteSpr == null)
			return noteSpr;
		// Stable per-slot MetaNote, refilled from the flat cmd above.
		var note = noteSpr.ref;
		// F3: the sustain binding is acquired LAZILY, at the sites that
		// actually add it to the render buffer. It used to be acquired
		// unconditionally whenever duration != 0 — including for notes
		// whose trail is never rendered (hit heads during an opponent
		// hold) — which starved the sustain free stack for the whole hold
		// and inflated the tier-1 live set far beyond the rendered
		// population on sustain-heavy charts.
		var sustainExists = duration != 0;
		var sustainSpr:VirtualSustain = null;

		// === PLAYFIELD EDITOR: pure render, zero gameplay ===
		// In playfieldEditorMode notes never hit, never miss, never judge:
		// no File.setJudgement/setHitFlag writes, no onNoteHit/onNoteMiss/
		// onSustainComplete dispatches, no receptor confirm dance — the
		// notes are ONLY drawn, and sustains are drawn whole (no clipping,
		// no resolve, no completion). The editor owns songPosition, and
		// the chart is never mutated by the renderer — the only writes to
		// it come from the editor input.
		if (parent.playfieldEditorMode) {
			var d = Std.int(-diff);
			if (parent.downScroll)
				d = -d;
			noteSpr.diff = d;
			noteSpr.globalIndex = _id;

			var lut = movementLUTs[lane][index];
			noteSpr.Sx = rec.x + lut.lookupX(noteSpr.diff);
			noteSpr.Sy = rec.y + lut.lookupY(noteSpr.diff);
			noteSpr.scale = lut.hasExtendedLUT ? lut.lookupScale(noteSpr.diff, rec.scale) * rec.scale : rec.scale;

			if (sustainExists)
				sustainSpr = notePool.getSustain(index, note, _id); // F3: lazy acquire at the path that consumes it

			if (sustainSpr != null) {
				sustainSpr.speed = parent.scrollSpeed;
				sustainSpr.scale = rec.scale;
				sustainSpr.length = Std.int(duration - SUSTAIN_TAIL);
				sustainSpr.w = Std.int(duration - SUSTAIN_TAIL);
				sustainSpr.followNote(noteSpr.Sx + receptor.sustainPivotX, noteSpr.Sy + receptor.sustainPivotY, index);
				sustainSpr.diff = Std.int(diff);
				if (lut.hasExtendedLUT) {
					sustainSpr.r = lut.lookupSustainRot(d);
					var scrollMul = lut.lookupScrollMul(d);
					if (scrollMul != 1.0) {
						noteSpr.diff = Math.round(d * scrollMul);
						sustainSpr.w = Math.round(sustainSpr.w * scrollMul);
					}
				} else {
					noteMovement.run(this, noteSpr, sustainSpr, receptor, index, note.type, false);
				}
				sustainSpr.ref = noteSpr; // F3: bind the ref at the acquire site
				virtualNoteBuffer.addSustain(sustainSpr, noteSpr);
			} else if (!lut.hasExtendedLUT) {
				noteMovement.run(this, noteSpr, null, receptor, index, note.type, false);
			}

			virtualNoteBuffer.addNote(noteSpr);
			return noteSpr;
		}

		// Deferred: leftover is only needed for sustain notes.
		var leftover:Int = 0;
		if (sustainExists)
			leftover = Std.int(pos - position);   // ms - ms

		// Judgement-gated state reads — the flat per-note bit, which lives
		// in the note's OWN shard: an in-RAM array allocated freshly zeroed
		// when the shard opens and destroyed when it closes (no manual
		// zero-out passes; a re-opened shard is automatically un-judged).
		var judged:Bool = File.getJudgement(_id);
		var isHit:Bool = judged && !File.getHitFlag(_id); // judged + flag=false → hit
		var isMissed:Bool = judged && File.getHitFlag(_id); // judged + flag=true → missed
		var isResolved:Bool = receptor.sustainResolved;

		var noteSprX = rec.x;
		var noteSprY = rec.y;

		var d = Std.int(-diff);
		if (parent.downScroll)
			d = -d;

		noteSpr.diff = d;
		// LUT lookup: precomputed offsets replace per-note Math.cos/Math.sin
		// With 2000 notes this eliminates 4000 trig calls/frame → 4000 L1-cache reads
		// When interp is baked in (hasExtendedLUT), scale/sustainRot/scrollMul are
		// applied inline here too — fully replacing the noteMovement.run() call.
		var lut = movementLUTs[lane][index];
		noteSpr.Sx = noteSprX + lut.lookupX(d);
		noteSpr.Sy = noteSprY + lut.lookupY(d);

		// Scale: when interp is baked, lookupScale returns a relative multiplier
		// (matching the Lua path: returnValue.scale * receptor.note.scale).
		// When no interp, lookupScale falls through to rec.scale directly.
		var lutExtended = lut.hasExtendedLUT;
		noteSpr.scale = lutExtended ? lut.lookupScale(d, rec.scale) * rec.scale : rec.scale;

		// F3: lazy sustain acquire — after the editor early-return, whenever
		// the trail renders or is held. Hit heads still run the sustain
		// section below every frame while the hold is in progress (their
		// trail follows the receptor and addSustain is unconditional at the
		// tail), so the binding is needed for every gameplay sustain note;
		// the waste removed is the editor path's acquire-then-early-return.
		if (sustainExists)
			sustainSpr = notePool.getSustain(index, note, _id);

		// Inline extended LUT: sustainRot + scrollMultiplier.
		// This eliminates the redundant noteMovement.run() call below when
		// the LUT already encodes the full formula output.
		if (lutExtended && sustainExists && sustainSpr != null) {
			sustainSpr.r = lut.lookupSustainRot(d);
			var scrollMul = lut.lookupScrollMul(d);
			if (scrollMul != 1.0) {
				noteSpr.diff = Math.round(d * scrollMul);
				sustainSpr.w = Math.round(sustainSpr.w * scrollMul);
			}
		}

		noteSpr.globalIndex = _id;

		var playable = strumline.playable && !(parent.botplay || RenderingMode.enabled);

		// --- Player side ---
		if (playable) {
			if (!isHit) {
				if (isMissed)
					noteSpr.initialAlpha = Note.defaultMissAlpha;

				if (!isMissed && judgeDiff < _cachedHitbox) {
					var noteToHit = receptor.noteToHit;
					var noteToHitExists = noteToHit != null;

					if (!noteToHitExists) {
						receptor.noteToHit = note;
						receptor.noteToHit_index = noteSpr.globalIndex;
					} else {
						var _pos = (MetaNote.metaNotePositionToSongTime(noteToHit.position) - pos) * _cachedScrollSpeed; // Match diff's units
						if (receptor.noteToHit_index != noteSpr.globalIndex && Math.abs(judgeDiff) < Math.abs(_pos)) {
							receptor.noteToHit = note;
							receptor.noteToHit_index = _id;
						}
					}
				}

				if (judgeDiff < -_cachedHitbox && !isMissed) {
					noteSpr.initialAlpha = Note.defaultMissAlpha;
					File.setHitFlag(_id, true); // chosen to miss
					isMissed = true;
					// Judged on the note's own flat shard bit — one note,
					// one judgement, one combo entry: every note of the
					// chart counts on its own timing.
					File.setJudgement(_id, true);

					var type = note.type;

					if (@:privateAccess parent.onNoteMiss.__listeners.length != 0)
						parent.onNoteMiss.dispatch(note);
					if (parent.field != null)
						parent.field.missNote(note);
					parent.missNote(note, _id);

					if (sustainExists && !isResolved) {
						sustainSpr.alpha = Sustain.defaultMissAlpha;
						receptor.sustainResolved = true;
						isResolved = true;
						parent.onSustainRelease.dispatch(note);
					}

					receptor.noteToHit = null;
					receptor.noteToHit_index = 0;

					var hud = parent.hud;
					if (SaveData.state.preferences.ratingPopup && hud != null) {
						hud.hideRatingPopup();
					}
				}
			}
		}
		// --- Opponent side ---
		else {
			if (!isHit && judgeDiff < 0) {
				// opponent hit: judged as hit (missed=false)
				File.setHitFlag(_id, false);
				isHit = true;
				// Judged on the note's own flat shard bit — one note, one
				// judgement, one combo entry. This is the botplay path too
				// (botplay routes the player strumline through the opponent
				// branch): every note of a dense spam burst hits and counts
				// on its own timing, 100% accurate, while the RENDER block
				// folds their pixels into one visual note.
				File.setJudgement(_id, true);

				if (!rec.confirmed())
					rec.confirm();

				receptor.confirmTimer.startTime = parent.startedCountdown ? parent.noteTime : parent.songPosition; // Use noteTime directly — already latency-corrected by PlayField

				// Dynamic hold threshold: scans forward for the next same-receptor note
				// and shortens the confirm window the closer that note is in time, so
				// the receptor can visually reset before the next press instead of
				// holding across the gap.
				var baseThreshold = sustainExists ? NOTE_HOLD_THRESHOLD_SUSTAIN : NOTE_HOLD_THRESHOLD;
				var dynamicThreshold = computeDynamicHoldThreshold(note, _id, baseThreshold, sustainExists ? duration : 0);

				var confirmWindow = sustainExists ? duration + dynamicThreshold : dynamicThreshold;
				if (sustainExists)
					receptor.confirmTimer.tailTime = receptor.confirmTimer.startTime + duration - (SUSTAIN_TAIL + SUSTAIN_TAIL_END);
				receptor.confirmTimer.endTime = receptor.confirmTimer.startTime + confirmWindow;
				// trace("started confirm" + parent.songPosition);

				receptor.sustainToHold_duration = 0;

				if (sustainExists) {
					receptor.sustainResolved = false;
					receptor.sustainToHold_duration = Std.int(duration);
					sustainSpr.followNote(rec.x + receptor.sustainPivotX, rec.y + receptor.sustainPivotY, index);
					sustainSpr.w = sustainSpr.length - leftover;
					if (sustainSpr.w < 0)
						sustainSpr.w = 0;
				}

				if (@:privateAccess parent.onNoteHit.__listeners.length != 0)
					parent.onNoteHit.dispatch(note, 0);
				if (parent.field != null)
					parent.field.hitNote(note, 0);
				parent.hitNote(note, 0, _id);

				// Tiny sustains never register an ending in the sustain pass
				// below (see the 80ms gate), so finish them right here: after
				// the note-hit callbacks, fire the sustain-finish callbacks.
				if (sustainExists && duration <= 80) {
					receptor.sustainResolved = true;
					isResolved = true;
					if (@:privateAccess parent.onSustainComplete.__listeners.length != 0)
						parent.onSustainComplete.dispatch(note);
					if (parent.field != null)
						parent.field.completeSustain(note);
					parent.completeSustain(note, _id);
				}
			}
		}

		// --- Sustain handling ---
		var sustainLength:Int = Std.int(duration) - SUSTAIN_TAIL;
		if (sustainExists) {
			sustainSpr.ref = noteSpr;
			sustainSpr.speed = parent.scrollSpeed;
			sustainSpr.scale = rec.scale;
			sustainSpr.length = sustainLength;
			sustainSpr.followNote(noteSpr.Sx + receptor.sustainPivotX, noteSpr.Sy + receptor.sustainPivotY, index);
			sustainSpr.diff = isHit ? 0 : Std.int(diff);

			// Sustains of 80ms or less never register as ending: the completion
			// pass below would otherwise flip the receptor from its confirm
			// animation to the press animation the moment such a tiny sustain
			// finishes (the key is usually still held), which reads as a
			// ghost press. Only real sustains get an ending at all.
			var sustainCompleted = duration > 80 && pos > position + sustainLength - SUSTAIN_TAIL_END;

			if (isResolved && !sustainCompleted && judged && playable)
				sustainSpr.alpha = Sustain.defaultMissAlpha;

			if (!isHit) {
				sustainSpr.w = sustainLength;
			} else {
				if (sustainSpr.w >= 0) {
					sustainSpr.followNote(rec.x + receptor.sustainPivotX, rec.y + receptor.sustainPivotY, index);
					sustainSpr.w = sustainLength - leftover;
					if (sustainSpr.w < 0)
						sustainSpr.w = 0;
				}

				if (sustainCompleted && !isResolved) {
					if (!movingBackward) {
						receptor.sustainResolved = true;
						isResolved = true;
					}

					if (playable && rec.confirmed())
						rec.press();

					receptor.sustainToHold = null;
					receptor.sustainToHold_index = 0;

					if (@:privateAccess parent.onSustainComplete.__listeners.length != 0)
						parent.onSustainComplete.dispatch(note);
					if (parent.field != null)
						parent.field.completeSustain(note);
					parent.completeSustain(note, _id);
				}
			}

			if (diff + sustainLength - SUSTAIN_TAIL_END < 0)
				receptor.sustainActive = !isResolved;
		}

		if (noteSpr != null) {
			// When the LUT has extended data (interp baked in), scale/sustainRot/
			// scrollMul were already applied inline above — skip the redundant
			// noteMovement.run() call. This saves ~2000 method calls + array
			// traversals + followNote() calls per frame for 2000 notes.
			if (!lutExtended)
				noteMovement.run(this, noteSpr, sustainSpr, receptor, index, note.type, isHit);
			if (sustainExists)
				virtualNoteBuffer.addSustain(sustainSpr, noteSpr);
		}

		if (!isHit)
			virtualNoteBuffer.addNote(noteSpr);

		return noteSpr;
	}

	var _cachedScrollSpeed:Float = 0;
	var _cachedHitbox:Float = 160;

	// Editor idle-skip state. TWO flags, one per pass, because the two
	// passes consume different work:
	//   _renderDirty — the CHART changed (or the strumlines/LUTs did). Only
	//                  update() may clear it, because update() is the pass
	//                  that re-reads the chart into virtualNoteBuffer.
	//   _bufferDirty — the BUFFER was refilled and the render pass has not
	//                  emitted it yet. Only renderNotes() may clear it.
	// One shared flag let a render that ran between a mutation and the next
	// update() clear the chart-changed bit, so the data pass skipped and the
	// edit never reached the screen until the next edit.
	var _lastDataPos:Float = 0;
	var _lastRenderPos:Float = 0;
	var _renderDirty:Bool = true;
	var _bufferDirty:Bool = true;

	/** Forces the next editor frame to re-read the chart and redraw. */
	inline function markRenderDirty() {
		_renderDirty = true;
	}
	// Reusable feed for the hold-threshold and hit-search probes. No
	// MetaNote allocation per scanned note.
	var scanCmd = new MetaNoteCmd();

	function setScrollSpeed(value:Float) {
		noteSpawner.spawnDist = 1600 / value;
		noteSpawner.despawnDist = 360 / Math.min(Math.max(value, 0.0001), 1.0);
		_cachedScrollSpeed = value;
		rebuildMovementLUTs();
		markRenderDirty();
		return value;
	}

	function resetStrumlines(resetAnims:Bool = true) {
		markRenderDirty();
		for (i in 0...strumlines.length) {
			var strumline = strumlines[i];
			strumline.x = STRUMLINE_X_OFFSET + Std.int(Main.INITIAL_WIDTH * (i / strumlines.length)); // v3.7: same /count layout as the creation loop (Main.STRUMLINE_COUNT)
			strumline.y = parent.downScroll ? Main.INITIAL_HEIGHT - STRUMLINE_Y_OFFSET_DOWNSCROLL : STRUMLINE_Y_OFFSET;
			if (resetAnims)
				strumline.resetAnimations();
			strumline.resetInputs();
		}
		rebuildMovementLUTs();
	}

	/**
	 * Rebuild all movement LUTs.  Call when:
	 *   - scrollDirection changes (noteskin swap)
	 *   - strumlines are reconfigured (resize, reposition)
	 *   - scrollSpeed changes (if interp is active, results depend on it)
	 *   - A custom noteFormula is set or cleared
	 *
	 * When noteMovement.hasInterp is true, builds per-lane LUTs using
	 * buildWithInterp(), baking the full formula output (position, scale,
	 * sustainRot, scrollMultiplier) into the LUT at every quantized diff.
	 * This eliminates both the per-note trig calls AND the VM dispatch.
	 *
	 * When no interp is active, builds per-lane LUTs using build() for
	 * standard linear scroll, eliminating only the trig calls.
	 */
	function rebuildMovementLUTs() {
		if (movementLUTs == null)
			movementLUTs = [];

		var hasInterp = noteMovement != null && noteMovement.hasInterp;
		var interp = hasInterp ? noteMovement.interp : null;
		var scrollSpeed = parent.scrollSpeed;

		for (sl in 0...strumlines.length) {
			var strumline = strumlines[sl];
			var mania = strumline.length; // number of receptors/lanes

			// Ensure the inner array exists and is the right size
			if (sl >= movementLUTs.length)
				movementLUTs.push([]);
			var laneArr = movementLUTs[sl];
			if (laneArr == null) {
				laneArr = [];
				movementLUTs[sl] = laneArr;
			}

			// Linear-scroll LUTs depend only on the strumline's direction, so
			// every receptor of one strumline shares ONE table. Before this,
			// each receptor owned an identical 4097-entry copy (~32 KB each).
			// Formula LUTs still need one per receptor (the formula receives
			// the receptor index and lane).
			var sharedLut:NoteMovementLUT = null;

			for (ri in 0...mania) {
				var receptor = strumline.receptors[ri];
				var rec = receptor.note;

				if (hasInterp && interp != null) {
					// Bake the full noteFormula into the LUT. Reuse the slot's
					// old object only when it is not the shared linear table
					// (slots 1+ can alias slot 0 after a linear build).
					var reusable = ri < laneArr.length && laneArr[ri] != null
						&& (ri == 0 || laneArr[ri] != laneArr[0]);
					var lut = reusable ? laneArr[ri] : new NoteMovementLUT();
					lut.buildWithInterp(interp, strumline.scrollDirection, scrollSpeed, rec.x, rec.y, rec.scale, ri, sl);
					if (ri < laneArr.length)
						laneArr[ri] = lut;
					else
						laneArr.push(lut);
				} else {
					// Linear scroll LUT (no formula): build once per strumline.
					if (sharedLut == null) {
						sharedLut = (laneArr.length > 0 && laneArr[0] != null) ? laneArr[0] : new NoteMovementLUT();
						sharedLut.build(strumline.scrollDirection);
					}
					if (ri < laneArr.length) {
						var old = laneArr[ri];
						laneArr[ri] = sharedLut;
						// Drop a distinct old LUT (interp → linear switch); a
						// slot that already aliases the shared table is kept.
						if (old != null && old != sharedLut)
							old.dispose();
					} else {
						laneArr.push(sharedLut);
					}
				}
			}

			// Trim excess per-lane LUTs if mania shrank. Never dispose the
			// shared linear table while the remaining slots still use it.
			while (laneArr.length > mania) {
				var old = laneArr.pop();
				if (old != null && old != sharedLut)
					old.dispose();
			}
		}

		// Trim excess strumline arrays
		while (movementLUTs.length > strumlines.length) {
			var oldArr = movementLUTs.pop();
			if (oldArr != null) {
				for (old in oldArr) {
					if (old != null)
						old.dispose();
				}
			}
		}
	}

	function resetPlayerStrumlines(resetAnims:Bool = true) {
		for (i in 0...strumlines.length) {
			var strumline = strumlines[i];
			if (!strumline.playable)
				continue;
			strumline.x = STRUMLINE_X_OFFSET + Std.int(Main.INITIAL_WIDTH * (i * 0.5));
			strumline.y = parent.downScroll ? Main.INITIAL_HEIGHT - STRUMLINE_Y_OFFSET_DOWNSCROLL : STRUMLINE_Y_OFFSET;
			if (resetAnims)
				strumline.resetAnimations();
			strumline.resetInputs();
		}
	}

	function resetNotes(songPosition:Float) {
		noteSpawner.resetNotes(songPosition);
	}

	function dispose() {
		virtualNoteBuffer.clear();

		// F5: teardown order matters. The static GPU buffers are cleared
		// FIRST — this resets bytePos of every contained element (receptors
		// and pooled notes alike) to -1 — and only then do the pool's own
		// references (free stacks, active arrays, slots) die, and only then
		// do the strumlines null their receptor.note fields. Anything that
		// accidentally touches an element mid-teardown sees a consistent
		// state, and no pooled Note can stay rooted by the pool after its
		// buffer membership ended.
		notesBuf.clear();
		sustainsBuf.clear();

		if (notePool != null) {
			notePool.dispose();
			notePool = null;
		}

		if (strumlines != null) {
			while (strumlines.length != 0) {
				var strumline = strumlines.pop();
				strumline.dispose();
			}
			strumlines = null;
		}

		if (movementLUTs != null) {
			for (laneArr in movementLUTs) {
				if (laneArr != null) {
					for (lut in laneArr) {
						if (lut != null)
							lut.dispose();
					}
				}
			}
			movementLUTs = null;
		}

		if (noteSpawner != null)
			noteSpawner = null;

		var display = parent.display;
		display.removeProgram(sustainProg);
		display.removeProgram(notesProg);

		// (minBottom is an instance field now — F12 — so it dies with the
		// spawner; nothing left to reset here.)
		for (i in 0...256) {
			var defaultHandle = NoteskinManager.get("default");
			NoteSystem.typeToHandle[i] = defaultHandle;
		}
	}
}
