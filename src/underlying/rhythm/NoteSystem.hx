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

	static var NOTE_HOLD_THRESHOLD_MIN = 4;
	static var NOTE_HOLD_RESET_BUFFER = 5;
	static var NOTE_HOLD_TIME_FAR_FACTOR = 4.0;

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
		var handle = typeToHandle[0];

		handle.loadTexture();

		if (notesBuf == null) {
			notesBuf = new Buffer<Note>(256, 256, false);
		}

		if (notesProg == null) {
			notesProg = new CustomProgram(notesBuf);
			Note.init(notesProg);
			handle.setProgramsTexture(notesProg);
			handle.setProgramsNoteShader(notesProg);
		}

		if (sustainsBuf == null) {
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

		var strumlineCount = Main.STRUMLINE_COUNT;
		for (i in 0...strumlineCount) {
			var strumline = new Strumline(STRUMLINE_X_OFFSET + Std.int(Main.INITIAL_WIDTH * (i / strumlineCount)),
				parent.downScroll ? Main.INITIAL_HEIGHT - STRUMLINE_Y_OFFSET_DOWNSCROLL : STRUMLINE_Y_OFFSET, typeToHandle[i], 0, 0, mania, this);
			strumline.playable = i == strumlineCount - 1;
			strumline.applyNoteskinProperties(typeToHandle[i], mania - 1);
			strumlines.push(strumline);
		}

		var columns = 1;
		for (strumline in strumlines) {
			if (strumline.receptors.length > columns)
				columns = strumline.receptors.length;
		}
		virtualNoteBuffer = new NoteVB(strumlines.length, columns);

		movementLUTs = [];
		rebuildMovementLUTs();

		notePool = new NotePool(this);
		noteSpawner = new NoteSpawner(this);
		noteMovement = new NoteMovementSystem(this);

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

		if (parent.playfieldEditorMode && !_renderDirty && pos == _lastDataPos) {
			if (notePool != null)
				notePool.applyPendingGrowth();
			return;
		}

		virtualNoteBuffer.clear();

		if (noteSpawner != null)
			noteSpawner.update(pos);

		_lastDataPos = pos;
		_renderDirty = false;
		_bufferDirty = true;

		//Sys.println('${notesBuf.length}, ${noteSpawner.top}, ${noteSpawner.bottom}'); test
	}

	function onSongPositionJump(pos:Float, pushToOffset:Float = 0) {
		_stableLastPos = pos;
		resetStrumlines();

		if (noteSpawner != null) {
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
		markRenderDirty();

		virtualNoteBuffer.clear();

		if (noteSpawner != null)
			noteSpawner.resetNotes(pos, 0, false, true);
	}

	private function refreshRendering(noteTime:Float) {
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
		if (parent.playfieldEditorMode && !_bufferDirty && pos == _lastRenderPos)
			return;
		_lastRenderPos = pos;
		_bufferDirty = false;

		var t = parent.playfieldEditorMode ? parent.songPosition : (parent.startedCountdown ? parent.noteTime : parent.songPosition);
		notePool.beginFrame();
		refreshRendering(t);
		try {
			renderVirtualNotes(pos);
			renderVirtualSustains(pos);
		} catch (e) {
			trace('NoteSystem render error: $e');
		}
		notePool.endFrame();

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
	// the same type and duration fold into the first one's sprite: the
	// head accumulates their alpha as occlusion shading (a missed member
	// dims with its own miss alpha) and every folded note skips its own
	// pooled element — the sprite-count win the AO look was built for.
	// Gameplay is untouched by the folding: each folded note still
	// judges, hits, misses and counts on its own timing, so combo
	// counting stays 100% accurate.
	// ==================================================================
	function renderVirtualNotes(pos:Float) {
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

				var mania = strumline.length;
				var baseScrollDir = strumReceptor.scrollDirection;
				if (downScroll)
					baseScrollDir += 180;

				var headVirtual:VirtualNote = null; // last rendered note of this column
				var headNote:Note = null; // its pooled render note
				var headRow:Float = 0; // its linear scroll row
				var noteToHitIdx = receptor.noteToHit_index;
				var hitSprite:Note = null;

				var k = 0;
				while (k < length) {
					var virtualNote:VirtualNote = index[k];
					k++;
					if (virtualNote == null)
						continue;

					var row = Math.floor((MetaNote.metaNotePositionToSongTime(virtualNote.renderPos) - pos) * scrollSpeed);

					// === AMBIENT OCCLUSION (render-side folding) ===
					if (headVirtual != null
						&& row == headRow
						&& virtualNote.ref.lane == headVirtual.ref.lane
						&& virtualNote.ref.type == headVirtual.ref.type
						&& virtualNote.ref.duration == headVirtual.ref.duration) {
						headVirtual.addedAlpha += 1.0;
						headVirtual.notesInOne++;
						if (headNote != null)
							headNote.addedAlpha = headVirtual.addedAlpha;
						if (noteToHitIdx == virtualNote.globalIndex)
							hitSprite = headNote;
						continue;
					}

					headVirtual = virtualNote;
					headRow = row;
					var handle = typeToHandle[virtualNote.ref.type];
					var note = notePool.acquireNote();
					note.addedAlpha = 0;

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

					headNote = note;
					if (noteToHitIdx == virtualNote.globalIndex)
						hitSprite = note;
				}
				receptor.noteToHit_sprite = hitSprite;
				receptor.noteToHit_spriteGen = (hitSprite != null) ? notePool.noteGeneration : -1;
			}
		}
	}

	function renderVirtualSustains(pos:Float) {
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

				var headSustain:VirtualSustain = null; // last rendered sustain of this column
				var headRow:Float = 0; // its linear scroll row

				for (k in 0...length) {
					var virtualSustain:VirtualSustain = index[k];
					if (virtualSustain == null)
						continue;

					var row = Math.floor((MetaNote.metaNotePositionToSongTime(virtualSustain.ref.renderPos) - pos) * scrollSpeed);

					// === AMBIENT OCCLUSION (render-side folding) ===
					if (headSustain != null
						&& row == headRow
						&& virtualSustain.ref.ref.type == headSustain.ref.ref.type
						&& virtualSustain.ref.ref.duration == headSustain.ref.ref.duration) {
						continue;
					}

					headSustain = virtualSustain;
					headRow = row;
					var handle = typeToHandle[virtualSustain.ref.ref.type];
					var sustain = notePool.acquireSustain();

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

		if (nextId >= len)
			return baseThreshold;

		File.readCmd(nextId, scanCmd);

		var timeGapMs = MetaNote.metaNotePositionToSongTime(scanCmd.position)
			- MetaNote.metaNotePositionToSongTime(currentNote.position);

		var availableTime = timeGapMs - sustainDuration;

		if (availableTime <= 0)
			return NOTE_HOLD_THRESHOLD_MIN;

		var farRef = baseThreshold * NOTE_HOLD_TIME_FAR_FACTOR;
		var timeProximity:Float = Math.max(0.0, 1.0 - (availableTime / farRef));

		var indexGap = Math.abs(scanCmd.index - currentNote.index);
		var indexProximity:Float = 1.0 / (1.0 + indexGap);

		var proximity = indexProximity * timeProximity;

		var dynamicThreshold = baseThreshold - (baseThreshold - NOTE_HOLD_THRESHOLD_MIN) * proximity;

		var maxScanGapMs = baseThreshold + sustainDuration + NOTE_HOLD_RESET_BUFFER + 1.0;
		var nextSameLaneId = nextId;
		var foundSameLane = false;
		var sameLaneTimeGap = 0.0;

		while (nextSameLaneId < len) {
			File.readCmd(nextSameLaneId, scanCmd);
			var gapMs = MetaNote.metaNotePositionToSongTime(scanCmd.position)
				- MetaNote.metaNotePositionToSongTime(currentNote.position);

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
		var posWithLatency = parent.songPosition;
		var late = posWithLatency - hitbox;
		var early = posWithLatency + hitbox;

		var p = File.lowerBoundPos(MetaNote.floatToMetaNotePosition(posWithLatency));
		if (p < spawner.bottom)
			p = spawner.bottom;
		if (p > spawner.top)
			p = spawner.top;
		var bi = p;
		if (bi >= spawner.top)
			bi = Int64.sub(spawner.top, 1);

		var bestId:Int64 = -1;
		var found = false;

		inline function consider(i:Int64, nPosMs:Float) {
			if (nPosMs < late || nPosMs > early)
				return;
			if (scanCmd.index == index && clampLane(scanCmd.lane, laneCount) == lane && !File.getJudgement(i)) {
				if (!found || i < bestId) {
					found = true;
					bestId = i;
				}
			}
		}

		var i = bi;
		while (i >= spawner.bottom) {
			File.readCmd(i, scanCmd);
			var nPosMs = MetaNote.metaNotePositionToSongTime(scanCmd.position);
			if (nPosMs < late)
				break;
			consider(i, nPosMs);
			i = Int64.sub(i, 1);
		}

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

		var note = noteSpr.ref;

		var sustainExists = duration != 0;
		var sustainSpr:VirtualSustain = null;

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
				sustainSpr = notePool.getSustain(index, note, _id);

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
				sustainSpr.ref = noteSpr;
				virtualNoteBuffer.addSustain(sustainSpr, noteSpr);
			} else if (!lut.hasExtendedLUT) {
				noteMovement.run(this, noteSpr, null, receptor, index, note.type, false);
			}

			virtualNoteBuffer.addNote(noteSpr);
			return noteSpr;
		}

		var leftover:Int = 0;
		if (sustainExists)
			leftover = Std.int(pos - position);   // ms - ms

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

		var lutExtended = lut.hasExtendedLUT;
		noteSpr.scale = lutExtended ? lut.lookupScale(d, rec.scale) * rec.scale : rec.scale;

		if (sustainExists)
			sustainSpr = notePool.getSustain(index, note, _id);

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
				File.setHitFlag(_id, false);
				isHit = true;
				File.setJudgement(_id, true);

				if (!rec.confirmed())
					rec.confirm();

				receptor.confirmTimer.startTime = parent.startedCountdown ? parent.noteTime : parent.songPosition; // Use noteTime directly — already latency-corrected by PlayField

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

	var _lastDataPos:Float = 0;
	var _lastRenderPos:Float = 0;
	var _renderDirty:Bool = true;
	var _bufferDirty:Bool = true;

	inline function markRenderDirty() {
		_renderDirty = true;
	}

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

			var sharedLut:NoteMovementLUT = null;

			for (ri in 0...mania) {
				var receptor = strumline.receptors[ri];
				var rec = receptor.note;

				if (hasInterp && interp != null) {
					var reusable = ri < laneArr.length && laneArr[ri] != null
						&& (ri == 0 || laneArr[ri] != laneArr[0]);
					var lut = reusable ? laneArr[ri] : new NoteMovementLUT();
					lut.buildWithInterp(interp, strumline.scrollDirection, scrollSpeed, rec.x, rec.y, rec.scale, ri, sl);
					if (ri < laneArr.length)
						laneArr[ri] = lut;
					else
						laneArr.push(lut);
				} else {
					if (sharedLut == null) {
						sharedLut = (laneArr.length > 0 && laneArr[0] != null) ? laneArr[0] : new NoteMovementLUT();
						sharedLut.build(strumline.scrollDirection);
					}
					if (ri < laneArr.length) {
						var old = laneArr[ri];
						laneArr[ri] = sharedLut;
						if (old != null && old != sharedLut)
							old.dispose();
					} else {
						laneArr.push(sharedLut);
					}
				}
			}

			while (laneArr.length > mania) {
				var old = laneArr.pop();
				if (old != null && old != sharedLut)
					old.dispose();
			}
		}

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

		for (i in 0...256) {
			var defaultHandle = NoteskinManager.get("default");
			NoteSystem.typeToHandle[i] = defaultHandle;
		}
	}
}
