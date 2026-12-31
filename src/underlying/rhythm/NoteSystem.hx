package underlying.rhythm;

import underlying.rhythm.NoteVB.VirtualNote;
import underlying.rhythm.NoteVB.VirtualSustain;
import underlying.rhythm.NoteMovementLUT;

private class JudgeEvent {
	public var id:Int64;
	public var timeMs:Float;
	public var seq:Int;
	public var lane:Int;
	public var index:Int;

	public inline function new() {}
}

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

	static var SHORT_SUSTAIN_MAX_MS = 80;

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
		resetVisualCoalesce();

		if (parent.playfieldEditorMode && !_renderDirty && pos == _lastDataPos) {
			if (notePool != null)
				notePool.applyPendingGrowth();
			return;
		}

		virtualNoteBuffer.clear();

		if (noteSpawner != null) {
			notePool.beginNoteWindow();
			noteSpawner.update(pos);
		}

		if (!parent.playfieldEditorMode)
			updateJudgement(parent.currentJudgeTimeMs());

		_lastDataPos = pos;
		_renderDirty = false;
		_bufferDirty = true;
	}

	function onSongPositionJump(pos:Float, pushToOffset:Float = 0) {
		_stableLastPos = pos;
		resetJudgement(true);
		resetStrumlines();

		if (noteSpawner != null) {
			noteSpawner.resetNotes(pos, pushToOffset, false);
		}
	}

	function onChartMutated(pos:Float) {
		_stableLastPos = pos;
		resetJudgement();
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

				var headVirtual:VirtualNote = null;
				var headNote:Note = null;
				var headRow:Float = 0;
				var noteToHitIdx = receptor.noteToHit_index;
				var hitSprite:Note = null;

				var k = 0;
				while (k < length) {
					var virtualNote:VirtualNote = index[k];
					k++;
					if (virtualNote == null)
						continue;

					var row = Math.floor((MetaNote.metaNotePositionToSongTime(virtualNote.renderPos) - pos) * scrollSpeed);

					if (headVirtual != null
						&& row == headRow
						&& virtualNote.ref.lane == headVirtual.ref.lane
						&& virtualNote.ref.type == headVirtual.ref.type
						&& virtualNote.ref.duration == headVirtual.ref.duration) {
						headVirtual.addedAlpha += 1.0 + virtualNote.addedAlpha;
						headVirtual.notesInOne = Int64.add(headVirtual.notesInOne, virtualNote.notesInOne);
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
					note.addedAlpha = virtualNote.addedAlpha;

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

				var mania = strumline.length;
				var baseScrollDir = strumReceptor.scrollDirection;
				var baseRot = baseScrollDir;
				if (downScroll) {
					baseRot += 180;
					baseScrollDir += 180;
				}

				var headSustain:VirtualSustain = null;
				var headRow:Float = 0;

				for (k in 0...length) {
					var virtualSustain:VirtualSustain = index[k];
					if (virtualSustain == null)
						continue;

					var row = Math.floor((MetaNote.metaNotePositionToSongTime(virtualSustain.ref.renderPos) - pos) * scrollSpeed);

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

	function finishShortSustain(receptor:Receptor, note:MetaNote, _id:Int64):Void {
		receptor.sustainResolved = true;
		receptor.sustainToHold = null;
		receptor.sustainToHold_index = 0;
		receptor.sustainToHold_duration = 0;
		if (@:privateAccess parent.onSustainComplete.__listeners.length != 0)
			parent.onSustainComplete.dispatch(note);
		if (parent.field != null)
			parent.field.completeSustain(note);
		parent.completeSustain(note, _id);
	}

	function computeDynamicHoldThreshold(_id:Int64, baseThreshold:Float, sustainDuration:Float = 0):Float {
		return File.holdThreshold(_id, baseThreshold, sustainDuration,
			NOTE_HOLD_THRESHOLD_MIN, NOTE_HOLD_RESET_BUFFER, NOTE_HOLD_TIME_FAR_FACTOR);
	}

	inline function resolveJudgeFollowers(index:Int64, state:Int):Int64 {
		return File.judgeResolveFollowers(index, NoteSpawner.SKIP_GAP_SECONDS, state);
	}

	function findPlayerHitNote(strumline:Strumline, index:Int, atMs:Float):Int64 {
		var lane = strumlines.indexOf(strumline);
		if (lane < 0)
			return -1;
		return File.judgeFindPlayerHit(lane, index, atMs, JUDGE_WINDOW_MS, strumlines.length);
	}

	static inline var JUDGE_WINDOW_MS:Float = 160.0;

	var _judgePrepared:Bool = false;
	var _judgeHasPeek:Bool = false;
	var _judgePeekId:Int64 = -1;
	var _judgePeekPosMs:Float = 0;
	var _judgePeekLane:Int = 0;
	var _judgePeekIndex:Int = 0;
	var _judgeAutoQueue:Array<JudgeEvent> = [];
	var _judgeMissQueue:Array<JudgeEvent> = [];
	var _judgeAutoHead:Int = 0;
	var _judgeMissHead:Int = 0;
	var _judgeSustainQueue:Array<JudgeEvent> = [];
	var _judgeSustainHead:Int = 0;
	var _judgeSeq:Int = 0;
	var _judgeEventPool:Array<JudgeEvent> = [];
	var _judgeNote:MetaNote = new MetaNote(0, 0, 0, 0, 0);
	var _judgeNoteCmd:MetaNoteCmd = new MetaNoteCmd();

	inline function acquireJudgeEvent(id:Int64, timeMs:Float, seq:Int, lane:Int, index:Int):JudgeEvent {
		var ev = _judgeEventPool.pop();
		if (ev == null)
			ev = new JudgeEvent();
		ev.id = id;
		ev.timeMs = timeMs;
		ev.seq = seq;
		ev.lane = lane;
		ev.index = index;
		return ev;
	}

	inline function releaseJudgeEvent(ev:JudgeEvent) {
		_judgeEventPool.push(ev);
	}

	function releaseJudgePrefix(queue:Array<JudgeEvent>, count:Int) {
		var i = 0;
		while (i < count) {
			var ev = queue[i++];
			if (ev != null)
				_judgeEventPool.push(ev);
		}
	}

	function releaseJudgeQueue(queue:Array<JudgeEvent>) {
		releaseJudgePrefix(queue, queue.length);
		queue.resize(0);
	}

	inline function readJudgeNote(id:Int64):MetaNote {
		File.readCmd(id, _judgeNoteCmd);
		_judgeNote.setFields(_judgeNoteCmd.position, _judgeNoteCmd.duration, _judgeNoteCmd.kind);
		return _judgeNote;
	}

	function resetJudgement(keepSustains:Bool = false) {
		_judgePrepared = false;
		_judgeHasPeek = false;
		releaseJudgeQueue(_judgeAutoQueue);
		releaseJudgeQueue(_judgeMissQueue);
		_judgeAutoHead = 0;
		_judgeMissHead = 0;
		if (!keepSustains) {
			releaseJudgeQueue(_judgeSustainQueue);
			_judgeSustainHead = 0;
			_judgeSeq = 0;
			return;
		}
		// Re-preparing the judge cursor must not cancel pending completions
		// of holds that are already hit.
		var i = 0;
		while (i < _judgeSustainHead) {
			releaseJudgeEvent(_judgeSustainQueue[i++]);
		}
		var kept:Array<JudgeEvent> = [];
		while (i < _judgeSustainQueue.length) {
			var ev = _judgeSustainQueue[i++];
			if (File.getJudgeState(ev.id) == 1)
				kept.push(ev);
			else
				releaseJudgeEvent(ev);
		}
		_judgeSustainQueue = kept;
		_judgeSustainHead = 0;
	}

	function receptorAt(lane:Int, index:Int):Receptor {
		if (lane < 0 || lane >= strumlines.length)
			return null;
		var recs = strumlines[lane].receptors;
		if (index < 0 || index >= recs.length)
			return null;
		return recs[index];
	}

	function scheduleSustainCompletion(id:Int64, note:MetaNote, lane:Int, index:Int) {
		var dur = note.duration;
		if (!(dur > SHORT_SUSTAIN_MAX_MS))
			return;
		var noteMs = MetaNote.metaNotePositionToSongTime(note.position);
		var ev = acquireJudgeEvent(id, noteMs + dur - (SUSTAIN_TAIL + SUSTAIN_TAIL_END), _judgeSeq++, lane, index);
		// Keep the sustain queue sorted by (time, seq); active sustains are few.
		var at = _judgeSustainQueue.length;
		while (at > _judgeSustainHead) {
			var prev = _judgeSustainQueue[at - 1];
			if (prev.timeMs < ev.timeMs || (prev.timeMs == ev.timeMs && prev.seq <= ev.seq))
				break;
			--at;
		}
		_judgeSustainQueue.insert(at, ev);
	}

	function peekJudgeHead():Bool {
		if (_judgeHasPeek)
			return true;
		if (!File.judgeNext())
			return false;
		_judgePeekId = File.judgeId();
		_judgePeekPosMs = File.judgePos() * 1000.0;
		var kind = File.judgeKind();
		_judgePeekLane = clampLane(File.kindLane(kind), strumlines.length);
		_judgePeekIndex = File.kindIndex(kind);
		_judgeHasPeek = true;
		return true;
	}

	function updateJudgement(atMs:Float) {
		if (parent.playfieldEditorMode)
			return;
		if (!_judgePrepared) {
			resetJudgement(true);
			_judgePrepared = true;
			File.judgePrepare(atMs / 1000.0 - 0.25, NoteSpawner.SKIP_GAP_SECONDS);
		}

		// Consume canonical judgement heads in fixed order up to the clock.
		while (peekJudgeHead() && _judgePeekPosMs <= atMs) {
			var id = _judgePeekId;
			var posMs = _judgePeekPosMs;
			var lane = _judgePeekLane;
			var idx = _judgePeekIndex;
			_judgeHasPeek = false;
			if (File.getJudgeState(id) != 0)
				continue;
			var auto = !strumlines[lane].playable || parent.botplay || RenderingMode.enabled;
			var ev = acquireJudgeEvent(id, auto ? posMs : posMs + JUDGE_WINDOW_MS, _judgeSeq++, lane, idx);
			if (auto)
				_judgeAutoQueue.push(ev);
			else
				_judgeMissQueue.push(ev);
		}

		// Merge auto hits, real-player miss deadlines, and sustain completions
		// by event time so combo/score order is independent of frame timing.
		// Every event kind uses the same strict deadline (< atMs). Events at
		// exactly atMs wait for the next update, so equal-time events always
		// resolve together in (time, kind, seq) order. A press exactly at
		// pos + 160 ms still hits because its miss deadline is not due yet.
		while (true) {
			var haveAuto = _judgeAutoHead < _judgeAutoQueue.length
				&& _judgeAutoQueue[_judgeAutoHead].timeMs < atMs;
			var haveMiss = _judgeMissHead < _judgeMissQueue.length
				&& _judgeMissQueue[_judgeMissHead].timeMs < atMs;
			var haveSus = _judgeSustainHead < _judgeSustainQueue.length
				&& _judgeSustainQueue[_judgeSustainHead].timeMs < atMs;
			if (!haveAuto && !haveMiss && !haveSus)
				break;
			var bestKind = -1;
			var bestTime = 0.0;
			var bestSeq = 0;
			if (haveAuto) {
				var e = _judgeAutoQueue[_judgeAutoHead];
				bestKind = 0; bestTime = e.timeMs; bestSeq = e.seq;
			}
			if (haveMiss) {
				var e = _judgeMissQueue[_judgeMissHead];
				if (bestKind < 0 || e.timeMs < bestTime || (e.timeMs == bestTime && (1 < bestKind || (1 == bestKind && e.seq < bestSeq)))) {
					bestKind = 1; bestTime = e.timeMs; bestSeq = e.seq;
				}
			}
			if (haveSus) {
				var e = _judgeSustainQueue[_judgeSustainHead];
				if (bestKind < 0 || e.timeMs < bestTime || (e.timeMs == bestTime && (2 < bestKind || (2 == bestKind && e.seq < bestSeq)))) {
					bestKind = 2; bestTime = e.timeMs; bestSeq = e.seq;
				}
			}
			if (bestKind == 0)
				processJudgeAuto(_judgeAutoQueue[_judgeAutoHead++]);
			else if (bestKind == 1)
				processJudgeMiss(_judgeMissQueue[_judgeMissHead++]);
			else
				processJudgeSustain(_judgeSustainQueue[_judgeSustainHead++]);
		}

		if (_judgeAutoHead >= _judgeAutoQueue.length) {
			releaseJudgeQueue(_judgeAutoQueue);
			_judgeAutoHead = 0;
		} else if (_judgeAutoHead > 256) {
			releaseJudgePrefix(_judgeAutoQueue, _judgeAutoHead);
			_judgeAutoQueue = _judgeAutoQueue.slice(_judgeAutoHead);
			_judgeAutoHead = 0;
		}
		if (_judgeMissHead >= _judgeMissQueue.length) {
			releaseJudgeQueue(_judgeMissQueue);
			_judgeMissHead = 0;
		} else if (_judgeMissHead > 256) {
			releaseJudgePrefix(_judgeMissQueue, _judgeMissHead);
			_judgeMissQueue = _judgeMissQueue.slice(_judgeMissHead);
			_judgeMissHead = 0;
		}
		if (_judgeSustainHead >= _judgeSustainQueue.length) {
			releaseJudgeQueue(_judgeSustainQueue);
			_judgeSustainHead = 0;
		} else if (_judgeSustainHead > 256) {
			releaseJudgePrefix(_judgeSustainQueue, _judgeSustainHead);
			_judgeSustainQueue = _judgeSustainQueue.slice(_judgeSustainHead);
			_judgeSustainHead = 0;
		}
	}

	function processJudgeAuto(ev:JudgeEvent) {
		if (File.getJudgeState(ev.id) != 0)
			return;
		File.setJudgeState(ev.id, 1);
		var followers = resolveJudgeFollowers(ev.id, 1);
		var note = readJudgeNote(ev.id);
		var lane = clampLane(note.lane, strumlines.length);
		var rec = receptorAt(lane, note.index);
		var dur = note.duration;
		var sustainExists = dur != 0;
		var shortSustain = sustainExists && dur <= SHORT_SUSTAIN_MAX_MS;
		if (rec != null) {
			var rn = rec.note;
			if (rn != null && !rn.confirmed())
				rn.confirm();
			rec.confirmTimer.startTime = ev.timeMs;
			var baseThreshold = sustainExists ? NOTE_HOLD_THRESHOLD_SUSTAIN : NOTE_HOLD_THRESHOLD;
			var dynamicThreshold = computeDynamicHoldThreshold(ev.id, baseThreshold, sustainExists ? dur : 0);
			var confirmWindow = sustainExists ? dur + dynamicThreshold : dynamicThreshold;
			if (sustainExists) {
				if (shortSustain)
					rec.confirmTimer.tailTime = Math.POSITIVE_INFINITY;
				else
					rec.confirmTimer.tailTime = ev.timeMs + dur - (SUSTAIN_TAIL + SUSTAIN_TAIL_END);
			}
			rec.confirmTimer.endTime = ev.timeMs + confirmWindow;
			rec.sustainToHold_duration = 0;
			if (sustainExists) {
				rec.sustainResolved = false;
				rec.sustainToHold_duration = Std.int(dur);
			}
		}
		if (@:privateAccess parent.onNoteHit.__listeners.length != 0)
			parent.onNoteHit.dispatch(note, 0);
		if (parent.field != null)
			parent.field.hitNote(note, 0);
		parent.hitNote(note, 0, ev.id, followers);
		if (shortSustain && rec != null)
			finishShortSustain(rec, note, ev.id);
		else if (sustainExists)
			scheduleSustainCompletion(ev.id, note, lane, note.index);
	}

	function processJudgeMiss(ev:JudgeEvent) {
		if (File.getJudgeState(ev.id) != 0)
			return;
		File.setJudgeState(ev.id, 3);
		var followers = resolveJudgeFollowers(ev.id, 3);
		var note = readJudgeNote(ev.id);
		var lane = clampLane(note.lane, strumlines.length);
		var rec = receptorAt(lane, note.index);
		var sustainExists = note.duration != 0;
		var wasResolved = rec != null && rec.sustainResolved;
		if (rec != null) {
			if (sustainExists && !wasResolved)
				rec.sustainResolved = true;
			rec.noteToHit = null;
			rec.noteToHit_index = 0;
		}
		if (@:privateAccess parent.onNoteMiss.__listeners.length != 0)
			parent.onNoteMiss.dispatch(note);
		if (parent.field != null)
			parent.field.missNote(note);
		parent.missNote(note, ev.id, Int64.add(followers, Int64.ofInt(1)));
		if (sustainExists && rec != null && !wasResolved)
			parent.onSustainRelease.dispatch(note);
		var hud = parent.hud;
		if (SaveData.state.preferences.ratingPopup && hud != null)
			hud.hideRatingPopup();
	}

	function processJudgeSustain(ev:JudgeEvent) {
		if (File.getJudgeState(ev.id) != 1)
			return;
		var lane = clampLane(ev.lane, strumlines.length);
		var rec = receptorAt(lane, ev.index);
		if (rec != null) {
			if (rec.sustainResolved)
				return;
			rec.sustainResolved = true;
			var playable = strumlines[lane].playable && !(parent.botplay || RenderingMode.enabled);
			if (playable && rec.note != null && rec.note.confirmed())
				rec.note.press();
			rec.sustainToHold = null;
			rec.sustainToHold_index = 0;
		}
		var note = readJudgeNote(ev.id);
		if (@:privateAccess parent.onSustainComplete.__listeners.length != 0)
			parent.onSustainComplete.dispatch(note);
		if (parent.field != null)
			parent.field.completeSustain(note);
		parent.completeSustain(note, ev.id);
	}

	function drawNote(pos:Float, cmd:MetaNoteCmd, diff:Float, _id:Int64, extraVisualCount:Int64 = 0):VirtualNote {
		var index = cmd.index;
		var duration:Float = cmd.duration;
		var position:Float = MetaNote.metaNotePositionToSongTime(cmd.position);
		var judgeDiff:Float = (position - pos) * _cachedScrollSpeed;

		var lane = clampLane(cmd.lane, strumlines.length);

		var strumline = strumlines[lane];
		var receptor = strumline.receptors[index];
		var rec = receptor.note;
		var sustainExists = duration != 0;
		var shortSustain = sustainExists && duration <= SHORT_SUSTAIN_MAX_MS;
		var sustainSpr:VirtualSustain = null;

		if (parent.playfieldEditorMode) {
			var editorNote = notePool.getNote(index, cmd, _id);
			if (editorNote == null)
				return null;
			var enote = editorNote.ref;
			var d = Std.int(-diff);
			if (parent.downScroll)
				d = -d;
			editorNote.diff = d;
			editorNote.globalIndex = _id;

			var lut = movementLUTs[lane][index];
			editorNote.Sx = rec.x + lut.lookupX(editorNote.diff);
			editorNote.Sy = rec.y + lut.lookupY(editorNote.diff);
			editorNote.scale = lut.hasExtendedLUT ? lut.lookupScale(editorNote.diff, rec.scale) * rec.scale : rec.scale;

			if (sustainExists)
				sustainSpr = notePool.getSustain(index, enote, _id);

			if (sustainSpr != null) {
				sustainSpr.speed = parent.scrollSpeed;
				sustainSpr.scale = rec.scale;
				sustainSpr.length = Std.int(duration - SUSTAIN_TAIL);
				sustainSpr.w = Std.int(duration - SUSTAIN_TAIL);
				sustainSpr.followNote(editorNote.Sx + receptor.sustainPivotX, editorNote.Sy + receptor.sustainPivotY, index);
				sustainSpr.diff = Std.int(diff);
				if (lut.hasExtendedLUT) {
					sustainSpr.r = lut.lookupSustainRot(d);
					var scrollMul = lut.lookupScrollMul(d);
					if (scrollMul != 1.0) {
						editorNote.diff = Math.round(d * scrollMul);
						sustainSpr.w = Math.round(sustainSpr.w * scrollMul);
					}
				} else {
					noteMovement.run(this, editorNote, sustainSpr, receptor, index, enote.type, false);
				}
				sustainSpr.ref = editorNote;
				virtualNoteBuffer.addSustain(sustainSpr, editorNote);
			} else if (!lut.hasExtendedLUT) {
				noteMovement.run(this, editorNote, null, receptor, index, enote.type, false);
			}

			virtualNoteBuffer.addNote(editorNote);
			return editorNote;
		}

		var leftover:Int = 0;
		if (sustainExists)
			leftover = Std.int(pos - position);

		var judgeState = File.getJudgeState(_id);
		var judged:Bool = (judgeState & 1) != 0;
		var isHit:Bool = judged && (judgeState & 2) == 0;
		var isMissed:Bool = judged && (judgeState & 2) != 0;
		var isResolved:Bool = receptor.sustainResolved;

		// Tap notes with the same lane, index, type, duration and pixel row
		// share one note-pool slot. Judgement still runs for every emitted
		// 0.05 ms skip group id; only the note-pool allocation is shared.
		var noteSpr:VirtualNote = null;
		var visualRep:VirtualNote = null;
		var coalesced = false;
		if (duration == 0) {
			var row = Math.floor(diff);
			var last = lastVisNote[lane][index];
			if (last != null && lastVisRow[lane][index] == row && lastVisType[lane][index] == cmd.type
					&& lastVisDur[lane][index] == duration) {
				visualRep = last;
				coalesced = true;
			}
			if (!isHit) {
				if (coalesced) {
					visualRep.notesInOne++;
					visualRep.addedAlpha += 1.0;
				} else {
					noteSpr = notePool.getNote(index, cmd, _id);
					if (noteSpr == null)
						return null;
					visualRep = noteSpr;
					lastVisNote[lane][index] = noteSpr;
					lastVisRow[lane][index] = row;
					lastVisType[lane][index] = cmd.type;
					lastVisDur[lane][index] = duration;
				}
			}
		} else {
			noteSpr = notePool.getNote(index, cmd, _id);
			if (noteSpr == null)
				return null;
			visualRep = noteSpr;
		}

		if (!isHit && visualRep != null && extraVisualCount > 0) {
			visualRep.addedAlpha += tooling.Tools.int64ToFloat(extraVisualCount);
			visualRep.notesInOne = Int64.add(visualRep.notesInOne, extraVisualCount);
		}

		var note:MetaNote;
		if (noteSpr != null) {
			note = noteSpr.ref;
		} else {
			scratchNote.setFields(cmd.position, cmd.duration, cmd.kind);
			note = scratchNote;
		}

		var lutExtended = false;
		if (noteSpr != null) {
			var d = Std.int(-diff);
			if (parent.downScroll)
				d = -d;
			noteSpr.diff = d;
			var lut = movementLUTs[lane][index];
			noteSpr.Sx = rec.x + lut.lookupX(d);
			noteSpr.Sy = rec.y + lut.lookupY(d);
			lutExtended = lut.hasExtendedLUT;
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
		}

		var playable = strumline.playable && !(parent.botplay || RenderingMode.enabled);

		// Judgement is handled by the deterministic judge stream. Draw code
		// only mirrors judge state for visuals and selects the next-hit sprite.
		if (isMissed && visualRep != null)
			visualRep.initialAlpha = Note.defaultMissAlpha;
		if (playable && !isHit && !isMissed && judgeDiff < _cachedHitbox) {
			var hitRef:MetaNote = visualRep != null ? visualRep.ref : note;
			var hitId:Int64 = visualRep != null ? visualRep.globalIndex : _id;
			var noteToHit = receptor.noteToHit;
			if (noteToHit == null || receptor.noteToHit_index == hitId) {
				receptor.noteToHit = hitRef;
				receptor.noteToHit_index = hitId;
			} else {
				var _pos = (MetaNote.metaNotePositionToSongTime(noteToHit.position) - pos) * _cachedScrollSpeed;
				if (Math.abs(judgeDiff) < Math.abs(_pos)) {
					receptor.noteToHit = hitRef;
					receptor.noteToHit_index = hitId;
				}
			}
		}

		var sustainLength:Int = Std.int(duration) - SUSTAIN_TAIL;
		if (sustainExists && sustainSpr != null) {
			sustainSpr.ref = noteSpr;
			sustainSpr.speed = parent.scrollSpeed;
			sustainSpr.scale = rec.scale;
			sustainSpr.length = sustainLength;
			sustainSpr.followNote(noteSpr.Sx + receptor.sustainPivotX, noteSpr.Sy + receptor.sustainPivotY, index);
			sustainSpr.diff = isHit ? 0 : Std.int(diff);

			var sustainCompleted = !shortSustain && pos > position + sustainLength - SUSTAIN_TAIL_END;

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

				// Long-sustain completion is dispatched by processJudgeSustain.
			}

			if (diff + sustainLength - SUSTAIN_TAIL_END < 0)
				receptor.sustainActive = !isResolved;
		}

		if (noteSpr != null) {
			if (!lutExtended)
				noteMovement.run(this, noteSpr, sustainSpr, receptor, index, cmd.type, isHit);
			if (sustainExists && sustainSpr != null)
				virtualNoteBuffer.addSustain(sustainSpr, noteSpr);
		}

		if (!isHit && noteSpr != null)
			virtualNoteBuffer.addNote(noteSpr);

		return visualRep;
	}

	var _cachedScrollSpeed:Float = 0;
	var _cachedHitbox:Float = 160;

	// Per-frame visual overlap map: last pool representative drawn for each
	// (strumline, receptor). Notes that land on the same pixel row with the
	// same lane, index, type and duration reuse it instead of taking a new
	// note-pool slot.
	var lastVisNote:Array<Array<VirtualNote>> = [];
	var lastVisRow:Array<Array<Float>> = [];
	var lastVisType:Array<Array<Int>> = [];
	var lastVisDur:Array<Array<Float>> = [];
	var scratchNote:MetaNote = new MetaNote(0, 0, 0, 0, 0);

	function resetVisualCoalesce() {
		var laneCount = strumlines.length;
		while (lastVisNote.length < laneCount) {
			lastVisNote.push([]);
			lastVisRow.push([]);
			lastVisType.push([]);
			lastVisDur.push([]);
		}
		for (lane in 0...laneCount) {
			var cols = strumlines[lane].receptors.length;
			while (lastVisNote[lane].length < cols) {
				lastVisNote[lane].push(null);
				lastVisRow[lane].push(0);
				lastVisType[lane].push(0);
				lastVisDur[lane].push(0);
			}
			for (j in 0...lastVisNote[lane].length)
				lastVisNote[lane][j] = null;
		}
	}

	var _lastDataPos:Float = 0;
	var _lastRenderPos:Float = 0;
	var _renderDirty:Bool = true;
	var _bufferDirty:Bool = true;

	inline function markRenderDirty() {
		_renderDirty = true;
	}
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
			strumline.x = STRUMLINE_X_OFFSET + Std.int(Main.INITIAL_WIDTH * (i / strumlines.length));
			strumline.y = parent.downScroll ? Main.INITIAL_HEIGHT - STRUMLINE_Y_OFFSET_DOWNSCROLL : STRUMLINE_Y_OFFSET;
			if (resetAnims)
				strumline.resetAnimations();
			strumline.resetInputs();
		}
		rebuildMovementLUTs();
	}

	function rebuildMovementLUTs() {
		if (movementLUTs == null)
			movementLUTs = [];

		var hasInterp = noteMovement != null && noteMovement.hasInterp;
		var interp = hasInterp ? noteMovement.interp : null;
		var scrollSpeed = parent.scrollSpeed;

		for (sl in 0...strumlines.length) {
			var strumline = strumlines[sl];
			var mania = strumline.length;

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
