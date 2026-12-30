package underlying.rhythm;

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

	var holdKeys:Array<Int> = [];
	var holdIndex:haxe.ds.IntMap<Int> = new haxe.ds.IntMap<Int>();
	var holdHeads:Array<Float> = [];
	var holdEnds:Array<Float> = [];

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
		while (i < holdKeys.length) {
			if (holdEnds[i] >= bottom) {
				if (holdHeads[i] < floorMs)
					floorMs = holdHeads[i];
				++i;
			} else {
				var last = holdKeys.length - 1;
				holdIndex.remove(holdKeys[i]);
				if (i != last) {
					var movedKey = holdKeys[last];
					holdKeys[i] = movedKey;
					holdHeads[i] = holdHeads[last];
					holdEnds[i] = holdEnds[last];
					holdIndex.set(movedKey, i);
				}
				holdKeys.pop();
				holdHeads.pop();
				holdEnds.pop();
			}
		}
		return floorMs;
	}

	inline function trackHold(id:Int64, headMs:Float, durMs:Float) {
		var key = Int64.toInt(id);
		var endMs = headMs + durMs;
		var i = holdIndex.get(key);
		if (i != null) {
			holdHeads[i] = headMs;
			holdEnds[i] = endMs;
			return;
		}
		holdIndex.set(key, holdKeys.length);
		holdKeys.push(key);
		holdHeads.push(headMs);
		holdEnds.push(endMs);
	}

	function clearHolds() {
		holdKeys.resize(0);
		holdIndex.clear();
		holdHeads.resize(0);
		holdEnds.resize(0);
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

		var skipGap = parent.parent.playfieldEditorMode ? 0.0 : SKIP_GAP_SECONDS;
		var dbgOn = Sys.getEnv("FOPV_TEST_DEBUG") == "1";
		var dbgT0 = haxe.Timer.stamp();
		File.timePrepare(toSec(fromMs), toSec(toMs), skipGap);
		var dbgT1 = haxe.Timer.stamp();
		var dbgN = 0;
		while (File.timeNext()) {
			dbgN++;
			if (dbgOn && dbgN % 2000 == 0)
				Sys.println('[spam-dbg] emitted $dbgN loopMs=${(haxe.Timer.stamp() - dbgT1) * 1000}');
			var p = File.timePos();
			var d = File.timeDur();
			var k = File.timeKind();
			var id = File.timeId();
			cmd.setFields(p, d, k);
			if (d > 0) {
				var headMs = MetaNote.metaNotePositionToSongTime(p);
				if (headMs <= pos)
					trackHold(id, headMs, d);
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
			parent.drawNote(pos, cmd, diff, id);
		}
		if (dbgOn && dbgN > 0 && dbgFrames < 12) {
			dbgFrames++;
			Sys.println('[spam-dbg] frame=$dbgFrames emitted=$dbgN from=$fromMs to=$toMs prepMs=${(dbgT1 - dbgT0) * 1000} loopMs=${(haxe.Timer.stamp() - dbgT1) * 1000}');
		}
	}

	static var dbgFrames:Int = 0;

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
		parent.notePool.compactSlots(newLo, newHi);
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
		var db = Int64.toInt(probeBottom) - Int64.toInt(windowLoId);
		var dt = Int64.toInt(probeTop) - Int64.toInt(windowHiId);
		if (db < 0) db = -db;
		if (dt < 0) dt = -dt;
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
			parent.notePool.compactSlots(probeBottom, probeTop);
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
