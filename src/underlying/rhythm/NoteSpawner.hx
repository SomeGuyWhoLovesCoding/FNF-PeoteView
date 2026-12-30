package underlying.rhythm;

private typedef PendingNote = {
	var pos:Float;
	var dur:Float;
	var kind:Int64;
	var id:Int64;
	var diff:Float;
	var extra:Int64;
	var lane:Int;
	var index:Int;
	var type:Int;
};

@:publicFields
class NoteSpawner {
	var bottomTime:Float;
	var topTime:Float;

	var minBottomTime:Float = -1e18;

	var windowLoId:Int64 = 0;
	var windowHiId:Int64 = 0;

	var _lastBottomTime:Float = 0;
	var _lastTopTime:Float = 0;

	var spawnDist:Float = 1300;
	var despawnDist:Float = 300;

	// Active sustains: a hold is pushed once, when its head crosses the
	// playhead, and stays until its tail despawns. A backward playhead step
	// clears the list and rebuilds it from the emitted window, so tracking
	// needs no id lookup.
	var holdHeads:Array<Float> = [];
	var holdEnds:Array<Float> = [];
	var lastHoldPos:Float = -1e18;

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

	var cmd = new MetaNoteCmd();
	var ghostHeadPos:Array<Float> = [];
	var ghostHeadType:Array<Int> = [];
	var ghostHeadDur:Array<Float> = [];

	// Notes at one song position wait here until the whole position is read,
	// so a skip range on the last note can add skipped-note alpha to every
	// lane's note in the chord. Slots are reused, so steady play allocates
	// nothing.
	var pending:Array<PendingNote> = [];
	var pendingCount:Int = 0;

	static var GHOST_WINDOW_SECONDS:Float = 0.0001;

	public static var SKIP_GAP_SECONDS:Float = 0.00005;

	static var FAST_WINDOW_WALK:Int = 1024;

	var notePoolNeedsEdgeRecycle:Bool = false;

	inline function toSec(ms:Float):Float {
		return ms / MetaNote.MS_PER_SECOND;
	}

	function holdFloor(pos:Float):Float {
		var bottom = pos - despawnDist;
		var floorMs = bottom;
		var i = 0;
		while (i < holdHeads.length) {
			if (holdEnds[i] >= bottom) {
				if (holdHeads[i] < floorMs)
					floorMs = holdHeads[i];
				++i;
			} else {
				var last = holdHeads.length - 1;
				if (i != last) {
					holdHeads[i] = holdHeads[last];
					holdEnds[i] = holdEnds[last];
				}
				holdHeads.pop();
				holdEnds.pop();
			}
		}
		return floorMs;
	}

	function trackHold(headMs:Float, durMs:Float) {
		holdHeads.push(headMs);
		holdEnds.push(headMs + durMs);
	}

	function clearHolds() {
		holdHeads.resize(0);
		holdEnds.resize(0);
		lastHoldPos = -1e18;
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

	function nextPending():PendingNote {
		if (pendingCount >= pending.length) {
			pending.push({
				pos: 0.0,
				dur: 0.0,
				kind: Int64.ofInt(0),
				id: Int64.ofInt(-1),
				diff: 0.0,
				extra: Int64.ofInt(0),
				lane: 0,
				index: 0,
				type: 0
			});
		}
		return pending[pendingCount];
	}

	function flushPending(pos:Float) {
		var i = 0;
		while (i < pendingCount) {
			var e = pending[i];
			cmd.setFields(e.pos, e.dur, e.kind);
			parent.drawNote(pos, cmd, e.diff, e.id, e.extra);
			++i;
		}
		pendingCount = 0;
	}

	// Spread the counts of skipped raw notes across the notes drawn at this
	// position by (lane, index, type). Notes that match no pending note fall
	// back to one visible note, so no skipped count is dropped.
	function distributeSkipped(count:Int, skipLo:Int64, skipHi:Int64) {
		var remaining = Int64.add(Int64.sub(skipHi, skipLo), Int64.ofInt(1));
		var lanes = parent.strumlines.length;
		var groups = File.timeSkipGroupCount();
		var g = 0;
		while (g < groups) {
			var n = File.timeSkipGroupNotes(g);
			var glane = File.timeSkipGroupLane(g);
			var gidx = File.timeSkipGroupIndex(g);
			var gtype = File.timeSkipGroupType(g);
			++g;
			if (!(n > 0))
				continue;
			if (glane < 0)
				glane = 0;
			else if (glane >= lanes)
				glane = lanes - 1;
			var matched = -1;
			var i = 0;
			while (i < count) {
				var e = pending[i];
				if (e.lane == glane && e.index == gidx && e.type == gtype) {
					matched = i;
					break;
				}
				++i;
			}
			if (matched >= 0) {
				var me = pending[matched];
				me.extra = Int64.add(me.extra, n);
				remaining = Int64.sub(remaining, n);
			}
		}
		if (!(remaining > 0))
			return;
		// Prefer a note that is not already hit, so the alpha stays visible.
		var fallback = count - 1;
		var i = 0;
		while (i < count) {
			var st = File.getJudgeState(pending[i].id);
			if ((st & 3) != 1) {
				fallback = i;
				break;
			}
			++i;
		}
		pending[fallback].extra = Int64.add(pending[fallback].extra, remaining);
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
		if (pos < lastHoldPos) {
			// Playhead moved backward (seek/scrub): rebuild the active hold
			// list from every hold in the emitted window.
			clearHolds();
		}
		var holdCrossLo = lastHoldPos;

		pendingCount = 0;
		var skipGap = parent.parent.playfieldEditorMode ? 0.0 : SKIP_GAP_SECONDS;
		File.timePrepare(toSec(fromMs), toSec(toMs), skipGap);
		while (File.timeNext()) {
			var p = File.timePos();
			var d = File.timeDur();
			var k = File.timeKind();
			var id = File.timeId();
			var skipLo = File.timeSkipLo();
			var skipHi = File.timeSkipHi();
			cmd.setFields(p, d, k);
			if (d > 0) {
				var headMs = MetaNote.metaNotePositionToSongTime(p);
				if (headMs <= pos && headMs > holdCrossLo)
					trackHold(headMs, d);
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

			if (pendingCount > 0 && pending[0].pos != p)
				flushPending(pos);
			var e = nextPending();
			e.pos = p;
			e.dur = d;
			e.kind = k;
			e.id = id;
			e.diff = diff;
			e.extra = Int64.ofInt(0);
			e.lane = lane;
			e.index = cmd.index;
			e.type = cmd.type;
			++pendingCount;

			if (skipLo >= 0 && skipHi >= skipLo)
				distributeSkipped(pendingCount, skipLo, skipHi);
		}
		flushPending(pos);
		lastHoldPos = pos;
	}

	function cullTimes(pos:Float) {
		var newBottom = pos - despawnDist;
		var floorMs = holdFloor(pos);
		if (floorMs < newBottom)
			newBottom = floorMs;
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
	}

	function syncEditorWindow(pos:Float) {
		var newBottom = pos - despawnDist;
		var floorMs = holdFloor(pos);
		if (floorMs < newBottom)
			newBottom = floorMs;
		var newTop = pos + spawnDist;
		if (newBottom == bottomTime && newTop == topTime)
			return;
		var probeBottom = File.lowerBoundPos(toSec(newBottom));
		var probeTop = File.upperBoundPos(toSec(newTop));
		var dbI = Int64.sub(probeBottom, windowLoId);
		if (dbI < 0) dbI = Int64.neg(dbI);
		var dtI = Int64.sub(probeTop, windowHiId);
		if (dtI < 0) dtI = Int64.neg(dtI);
		var db = dbI > Int64.ofInt(FAST_WINDOW_WALK) ? FAST_WINDOW_WALK + 1 : Int64.toInt(dbI);
		var dt = dtI > Int64.ofInt(FAST_WINDOW_WALK) ? FAST_WINDOW_WALK + 1 : Int64.toInt(dtI);
		if (db + dt > FAST_WINDOW_WALK) {
			jumpWindow(newBottom, newTop, probeBottom, probeTop);
		} else {
			bottomTime = newBottom;
			topTime = newTop;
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
		}
		parent.notePool.reserveWindow(windowLoId, windowHiId);
	}

	function jumpWindow(newBottom:Float, newTop:Float, probeBottom:Int64, probeTop:Int64) {
		clearHolds();
		parent.notePool.recycleWindowRange(windowLoId, windowHiId);
		bottomTime = newBottom;
		topTime = newTop;
		windowLoId = probeBottom;
		windowHiId = probeTop;
		curBottomNote = null;
		curTopNote = null;
	}

	function recycleWindowForEdit() {
		parent.notePool.recycleWindowRange(windowLoId, windowHiId);
	}

	function resetNotes(songPosition:Float, pushToOffset:Float = 0, resetStrumlinesAfter:Bool = true, lightReset:Bool = false) {
		var pf = parent.parent;
		if (pf.disposed || pf.died)
			return;

		clearHolds();

		if (!lightReset)
			parent.notePool.reset();
		else
			notePoolNeedsEdgeRecycle = true;

		var len = File.getLength();
		var songPos = songPosition;
		if (len <= 0) {
			bottomTime = songPos - despawnDist;
			topTime = songPos + spawnDist;
			windowLoId = 0;
			windowHiId = 0;
			minBottomTime = songPos + pushToOffset;
			return;
		}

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

		curBottomNote = null;
		curTopNote = null;

		if (resetStrumlinesAfter && !lightReset)
			parent.resetStrumlines();
	}
}
