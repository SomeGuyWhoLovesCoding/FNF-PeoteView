package gameplay;

import lime.ui.KeyCode;
import lime.ui.KeyModifier;
import lime.ui.MouseButton;
import lime.ui.MouseCursor;
import lime.ui.MouseWheelMode;
import sprites.text.Text;




@:publicFields
class StrumlineNoteInteraction {
	static inline var CLICK_SLOP:Float = 8.0;

	static inline var WHEEL_SEEK_MS:Float = 125.0;

	static inline var CTRL_SEEK_MULT:Float = 4.0;

	static inline var SQUARE_SIZE:Int = 40;

	static inline var MIN_SUSTAIN_MS:Float = 0.0;

	var parent(default, null):PlayField;

	var isDown:Bool = false;
	var downX:Float = 0;
	var downY:Float = 0;
	var moved:Bool = false;
	var downOnGrid:Bool = false;
	var downLane:Int = -1;
	var downStrumline:Int = -1;
	var downTimeMs:Float = 0;
	var downNoteId:Int64 = -1;

	var holdDragArmed:Bool = false;
	static inline var HOLD_DRAG_THRESHOLD_PX:Float = 36;

	var panning:Bool = false;
	var panStartPos:Float = 0;
	var panStartY:Float = 0;

	var holdEditing:Bool = false;
	var holdDurationMs:Float = 0;

	// Spam marker editing (marker mode). Duration is the marker's time span,
	// density is notes per second (step = 1 / density).
	static inline var MARKER_MIN_NOTES:Float = 8.0;
	static inline var MARKER_MAX_NOTES:Float = 4294967295.0;
	static inline var SPAM_MARKER_SPRITES:Int = 128;
	static inline var SPAM_MARKER_MAX_VISIBLE:Int = 64;

	var markerHolding:Bool = false;
	var markerBlocked:Bool = false;
	var heldMarkerId:Int64 = -1;
	var heldMarkerBasePos:Float = 0;
	var heldMarkerDurationMs:Float = 0;
	var heldMarkerStep:Float = 0;
	var heldMarkerDensity:Float = 0;
	var heldMarkerDensityLevel:Int = 0;
	var heldMarkerCount:Float = 0;
	var heldMarkerIndex:Int = 0;
	var heldMarkerLane:Int = 0;
	var heldMarkerStrumline:Int = -1;
	var heldMarkerType:Int = 0;
	var heldMarkerNoteDur:Float = 0;

	var selectedMarkerIds:Array<Int64> = [];
	var hoverMarkerId:Int64 = -1;
	var hoverMarkerBasePos:Float = 0;
	var hoverMarkerDurationMs:Float = 0;
	var hoverMarkerStep:Float = 0;
	var hoverMarkerDensity:Float = 0;
	var hoverMarkerCount:Float = 0;
	var hoverMarkerIndex:Int = 0;
	var hoverMarkerLane:Int = 0;
	var hoverMarkerStrumline:Int = -1;
	var hoverMarkerType:Int = 0;
	var hoverMarkerNoteDur:Float = 0;

	var hoverX:Float = 0;
	var hoverY:Float = 0;
	var hoverLane:Int = -1;
	var hoverStrumline:Int = -1;
	var hoverTimeMs:Float = 0;
	var hoverOccupied:Bool = false;
	var ctrlPressed:Bool = false;
	var shiftPressed:Bool = false;

	static inline var PAN_INTENSITY:Float = 3.0;
	static inline var SHIFT_SCROLL_DIVISOR:Float = 3.0;
	var panVelocityMs:Float = 0;
	var panLastTimeMs:Float = 0;
	var panFlingMs:Float = 0;

	var tripleClicks:Int = 0;
	var tripleLastMs:Float = 0;
	var tripleLastX:Float = 0;
	var tripleLastY:Float = 0;

	var eventGhost:RepeatSprite;
	var editorEvents:Array<{name:String, value1:String, value2:String, time:Float}> = [];
	var hoverEventLane:Bool = false;
	var hoverEventTimeMs:Float = 0;
	var eventsLoaded:Bool = false;
	var chartPath:String = "";

	var eventMarkerBuf:Buffer<RepeatSprite>;
	var eventMarkerProg:CustomProgram;
	var eventMarkers:Array<RepeatSprite> = [];

	function eventLaneX():Float {
		var noteSystem = parent.noteSystem;
		if (noteSystem == null || noteSystem.strumlines.length == 0)
			return 0;
		var strumline = noteSystem.strumlines[0];
		if (strumline.length == 0 || strumline.receptors[0] == null)
			return 0;
		var note = strumline.receptors[0].note;
		var cx = note.x + note.w * strumline.scale * 0.5;
		return cx - note.w * strumline.scale * 1.5;
	}
	var square:RepeatSprite;
	var holdTail:RepeatSprite;
	var squareBuf:Buffer<RepeatSprite>;
	var squareProg:CustomProgram;
	var spamMarkerBuf:Buffer<RepeatSprite>;
	var spamMarkerProg:CustomProgram;
	var spamMarkerSprites:Array<RepeatSprite> = [];
	var markerDensityText:Text;

	var gridLines:Array<RepeatSprite> = [];
	var gridBuf:Buffer<RepeatSprite>;
	var gridProg:CustomProgram;
	var gridActive:Bool = false;
	var selReadCmd:MetaNoteCmd = new MetaNoteCmd();

	var gridLastPos:Float = Math.NaN;
	var gridLastSpeed:Float = 0;
	var gridLastAlpha:Float = -1;
	static inline var GRID_MAX_ROWS:Int = 64;

	var marqueeing:Bool = false;
	var marqueeX0:Float = 0;
	var marqueeY0:Float = 0;
	var marqueeX1:Float = 0;
	var marqueeY1:Float = 0;
	var marqueeAdditive:Bool = false;
	var selectionBox:SelectionBoxSprite;
	var selectionBounds:SelectionBoxSprite;
	var selBuf:Buffer<RepeatSprite>;
	var selProg:CustomProgram;

	var display(default, null):CustomDisplay;

	var eventsActive(default, null):Bool = false;

	function new(parent:PlayField) {
		this.parent = parent;
		display = parent.display;

		squareBuf = new Buffer<RepeatSprite>(4, 2, true);
		squareProg = new CustomProgram(squareBuf);
		spamMarkerBuf = new Buffer<RepeatSprite>(SPAM_MARKER_SPRITES, 2, true);
		spamMarkerProg = new CustomProgram(spamMarkerBuf);
		markerDensityText = new Text('spamMarkerDensity', 0, 0, display, "", "vcr");
		markerDensityText.scale = 0.55;
		markerDensityText.color = 0xFFE600FF;
		markerDensityText.outlineColor = 0x000000FF;
		markerDensityText.outlineSize = 1;
		markerDensityText.alpha = 0;
		square = new RepeatSprite(0, 0, SQUARE_SIZE, SQUARE_SIZE);
		square.c = 0x00FF00FF;
		square.c.aF = 0.35;
		square.r = 45;
		holdTail = new RepeatSprite(0, 0, 0, 0);
		holdTail.c = 0xFF0000FF;
		holdTail.c.aF = 0.4;
		holdTail.r = 0;
		eventGhost = new RepeatSprite(0, 0, SQUARE_SIZE, SQUARE_SIZE);
		eventGhost.c = 0x8000FFFF;
		eventGhost.c.aF = 0.35;
		eventGhost.r = 45;
		eventMarkerBuf = new Buffer<RepeatSprite>(32, 2, true);
		eventMarkerProg = new CustomProgram(eventMarkerBuf);
		gridBuf = new Buffer<RepeatSprite>(GRID_MAX_ROWS * 2, 2, true);
		gridProg = new CustomProgram(gridBuf);
		selBuf = new Buffer<RepeatSprite>(10, 2, true);
		selProg = new CustomProgram(selBuf);
		selectionBox = new SelectionBoxSprite();
		selectionBounds = new SelectionBoxSprite();
		selectionBounds.setTint(0x00FFFFFF, 0x00FFFFFF, 0.14, 0.75);
	}

	function addEvents() {
		if (eventsActive || parent.disposed)
			return;
		eventsActive = true;
		#if !android
		var window = Application.current.window;
		window.onKeyDown.add(keyDown);
		window.onKeyUp.add(keyUp);
		window.onMouseMove.add(mouseMove);
		window.onMouseDown.add(mouseDown);
		window.onMouseUp.add(mouseUp);
		window.onMouseWheel.add(mouseWheel);
		#end
	}

	function removeEvents() {
		if (!eventsActive)
			return;
		eventsActive = false;
		#if !android
		var window = Application.current.window;
		window.onKeyDown.remove(keyDown);
		window.onKeyUp.remove(keyUp);
		window.onMouseMove.remove(mouseMove);
		window.onMouseDown.remove(mouseDown);
		window.onMouseUp.remove(mouseUp);
		window.onMouseWheel.remove(mouseWheel);
		#end
	}

	function keyDown(code:KeyCode, mod:KeyModifier) {
		if ((mod & KeyModifier.CTRL) != 0)
			ctrlPressed = true;
		if ((mod & KeyModifier.SHIFT) != 0)
			shiftPressed = true;
	}

	function keyUp(code:KeyCode, mod:KeyModifier) {
		if ((mod & KeyModifier.CTRL) == 0)
			ctrlPressed = false;
		if ((mod & KeyModifier.SHIFT) == 0)
			shiftPressed = false;
	}


	inline function toLocal(x:Float, y:Float):{x:Float, y:Float} {
		var peoteView = Main.current.peoteView;
		return {x: display.localX(x, peoteView), y: display.localY(y, peoteView)};
	}

	inline function playheadMs():Float {
		if (parent.playfieldEditorMode) {
			var em = parent.editorMode;
			if (em != null)
				return em.smoothPosition;
			return parent.songPosition;
		}
		return !parent.startedCountdown ? parent.songPosition : parent.noteTime;
	}

	function yToTimeMs(y:Float, receptorY:Float):Float {
		var scrollSpeed = parent.scrollSpeed;
		if (scrollSpeed <= 0)
			scrollSpeed = 1;

		var d = y - receptorY;
		var linear = parent.downScroll ? playheadMs() - d / scrollSpeed : playheadMs() + d / scrollSpeed;

		if (lutCtx == null)
			return linear;

		function centerYAtDiff(q:Int):Float {
			var scale = lutCtx.hasExtendedLUT ? lutCtx.lookupScale(q, lutCtxScale) * lutCtxScale : lutCtxScale;
			return lutCtxNoteY + lutCtx.lookupY(q) + (lutCtxNoteH * scale) * 0.5;
		}

		var lo = lutCtx.minDiff;
		var hi = lutCtx.maxDiff;
		var found = false;
		var bestQ = lo;

		while (lo <= hi) {
			var mid = (lo + hi) >> 1;
			var cy = centerYAtDiff(mid);
			if (cy > y) {
				lo = mid + 1;
				bestQ = mid;
			} else {
				hi = mid - 1;
				bestQ = mid;
			}
			found = true;
		}

		if (!found)
			return linear;

		var t = playheadMs() - bestQ / scrollSpeed;
		if (parent.downScroll)
			t = playheadMs() + bestQ / scrollSpeed;
		return t;
	}

	var lutCtx:NoteMovementLUT = null;
	var lutCtxNoteY:Float = 0;
	var lutCtxNoteH:Float = 0;
	var lutCtxScale:Float = 1;

	function timeToY(timeMs:Float, receptorY:Float):Float {
		var scrollSpeed = parent.scrollSpeed;
		if (scrollSpeed <= 0)
			scrollSpeed = 1;
		var d = (timeMs - playheadMs()) * scrollSpeed;
		return parent.downScroll ? receptorY - d : receptorY + d;
	}

	inline function snapTime(timeMs:Float):Float {
		return File.editorSnapTimeMs(timeMs, parent.editorMode.snapMs);
	}

	function pasteCursorSlot():{index:Int, lane:Int, timeMs:Float} {
		if (hoverLane < 0 || hoverStrumline < 0)
			return null;
		var strumlines = parent.noteSystem.strumlines;
		if (hoverStrumline >= strumlines.length)
			return null;
		var strumline = strumlines[hoverStrumline];
		if (hoverLane >= strumline.length)
			return null;
		return {index: hoverLane, lane: hoverStrumline, timeMs: hoverTimeMs};
	}

	function detectHitbox(x:Float, y:Float):Bool {
		hoverLane = -1;
		hoverStrumline = -1;
		hoverTimeMs = 0;
		hoverOccupied = false;

		var noteSystem = parent.noteSystem;
		if (noteSystem == null)
			return false;
		var strumlines = noteSystem.strumlines;
		if (strumlines.length == 0)
			return false;

		for (si in 0...strumlines.length) {
			var strumline = strumlines[si];
			if (strumline.length == 0)
				continue;
			var anchor = strumline.receptors[0].note;
			for (li in 0...strumline.length) {
				var note = strumline.receptors[li].note;
				var halfW = (note.w * strumline.scale) * 0.5 + SQUARE_SIZE * 0.25;
				var cx = note.x + note.w * strumline.scale * 0.5;
				if (x >= cx - halfW && x <= cx + halfW) {
					hoverLane = li;
					hoverStrumline = si;
					var luts = noteSystem.movementLUTs;
					if (luts != null && si < luts.length && li < luts[si].length) {
						lutCtx = luts[si][li];
						lutCtxNoteY = note.y;
						lutCtxNoteH = note.h;
						lutCtxScale = note.scale;
					} else {
						lutCtx = null;
					}
					hoverTimeMs = snapTime(yToTimeMs(y, anchor.y));
					hoverOccupied = findNoteNear(li, si, hoverTimeMs) >= 0;
					return true;
				}
			}
		}
		return false;
	}

	function findNoteAt(lane:Int, strumlineIdx:Int, timeMs:Float):Int64 {
		return File.findNoteAt(lane, strumlineIdx, MetaNote.floatToMetaNotePosition(timeMs),
			parent.noteSystem.strumlines.length);
	}

	function findNoteNear(lane:Int, strumlineIdx:Int, timeMs:Float):Int64 {
		var target = MetaNote.floatToMetaNotePosition(timeMs);
		var tol = MetaNote.floatToMetaNotePosition(parent.editorMode.snapMs * 0.5);
		return File.findNoteNear(lane, strumlineIdx, target, tol,
			parent.noteSystem.strumlines.length);
	}

	function findNotesNear(lane:Int, strumlineIdx:Int, timeMs:Float):Array<Int64> {
		var target = MetaNote.floatToMetaNotePosition(timeMs);
		var tol = MetaNote.floatToMetaNotePosition(parent.editorMode.snapMs * 0.5);
		var count = File.findNotesNear(lane, strumlineIdx, target, tol,
			parent.noteSystem.strumlines.length);
		var ids:Array<Int64> = [];
		for (k in 0...Int128.toInt(count))
			ids.push(File.getRangeNoteAt(k));
		return ids;
	}


	function recomputeMarqueeSelection() {
		var em = parent.editorMode;
		var noteSystem = parent.noteSystem;
		if (em == null || em.edits == null || noteSystem == null)
			return;
		var strumlines = noteSystem.strumlines;
		if (strumlines.length == 0)
			return;

		var minX = Math.min(marqueeX0, marqueeX1);
		var maxX = Math.max(marqueeX0, marqueeX1);
		var minY = Math.min(marqueeY0, marqueeY1);
		var maxY = Math.max(marqueeY0, marqueeY1);
		if (maxX - minX < 1 || maxY - minY < 1)
			return;

		var siLo:Array<Float> = [];
		var siHi:Array<Float> = [];
		var globalLo:Float = 0;
		var globalHi:Float = 0;
		var haveSpan:Bool = false;
		var luts = noteSystem.movementLUTs;
		for (si in 0...strumlines.length) {
			var strumline = strumlines[si];
			if (strumline.length == 0 || strumline.receptors[0] == null) {
				siLo.push(0);
				siHi.push(-1);
				continue;
			}
			var note = strumline.receptors[0].note;
			if (luts != null && si < luts.length && luts[si].length > 0) {
				lutCtx = luts[si][0];
				lutCtxNoteY = note.y;
				lutCtxNoteH = note.h;
				lutCtxScale = note.scale;
			} else {
				lutCtx = null;
			}
			var halfH = Math.max(1.0, note.h * note.scale * 0.5);
			var t0 = yToTimeMs(minY - halfH, note.y);
			var t1 = yToTimeMs(maxY + halfH, note.y);
			if (t0 > t1) {
				var tmp = t0;
				t0 = t1;
				t1 = tmp;
			}
			var lo = MetaNote.floatToMetaNotePosition(t0);
			var hi = MetaNote.floatToMetaNotePosition(t1);
			siLo.push(lo);
			siHi.push(hi);
			if (!haveSpan) {
				globalLo = lo;
				globalHi = hi;
				haveSpan = true;
			} else {
				if (lo < globalLo)
					globalLo = lo;
				if (hi > globalHi)
					globalHi = hi;
			}
		}
		if (!haveSpan)
			return;

		var len = File.getLength();
		var noteCount = Int128.toInt64(len);
		var loIdx:Int64 = File.lowerBoundPos(globalLo);

		var ids:Array<Int64> = [];
		var i = loIdx;
		while (i < noteCount) {
			var n = File.getNote(i);
			if (n.position > globalHi)
				break;
			var si = NoteSystem.clampLane(n.lane, strumlines.length);
			if (n.position >= siLo[si] && n.position <= siHi[si]) {
				var strumline = strumlines[si];
				if (n.index >= 0 && n.index < strumline.length && strumline.receptors[n.index] != null) {
					var note = strumline.receptors[n.index].note;
					var halfW = note.w * strumline.scale * 0.5;
					var cx = note.x + halfW;
					var cy = drawnCenterY(note, strumline, si, n.position);
					var halfH = note.h * note.scale * 0.5;
					var xTouch = cx + halfW >= minX && cx - halfW <= maxX;
					var yTouch = cy + halfH >= minY && cy - halfH <= maxY;
					if (xTouch && yTouch)
						ids.push(i);
				}
			}
			i++;
		}

		if (ids.length > 0) {
			clearSelectedMarkers();
		} else {
			if (!marqueeAdditive)
				clearSelectedMarkers();
			var markerCount = File.editorSpamCount();
			for (mi in 0...markerCount) {
				var basePos = File.editorSpamBasePosAt(mi);
				var step = File.editorSpamStepAt(mi);
				var cnt = File.editorSpamCountAt(mi);
				var index = File.editorSpamIndexAt(mi);
				var lane = File.editorSpamLaneAt(mi);
				var id = File.editorSpamIdAt(mi);
				var head = spamMarkerRect(basePos, index, lane);
				if (head == null)
					continue;
				var spanSec = markerSpans(step, cnt) / 1000.0;
				var tail = spamMarkerRect(basePos + spanSec, index, lane);
				var tailY = tail != null ? tail.cy : head.cy;
				var mMinX = head.x;
				var mMaxX = head.x + head.w;
				var mMinY = Math.min(head.cy, tailY);
				var mMaxY = Math.max(head.cy, tailY);
				if (mMaxX >= minX && mMinX <= maxX && mMaxY >= minY && mMinY <= maxY) {
					if (marqueeAdditive)
						toggleMarker(id);
					else if (!isMarkerSelected(id))
						selectedMarkerIds.push(id);
				}
			}
		}
		if (marqueeAdditive)
			em.edits.addIdsToSelection(ids);
		else
			em.edits.selectIds(ids);
	}

	function drawnCenterY(note:Note, strumline:Strumline, si:Int, position:Float):Float {
		var renderPos = playheadMs();
		var timeMs = MetaNote.metaNotePositionToSongTime(position);
		var d = -(timeMs - renderPos) * scrollSpeedClamped();
		if (parent.downScroll)
			d = -d;
		var luts = parent.noteSystem != null ? parent.noteSystem.movementLUTs : null;
		var lut = strumline.receptors[0] != null && luts != null && si < luts.length && luts[si].length > 0 ? luts[si][0] : null;
		var scale = lut != null && lut.hasExtendedLUT ? lut.lookupScale(Std.int(d), note.scale) * note.scale : note.scale;
		return note.y + (lut != null ? lut.lookupY(Std.int(d)) : Std.int(d)) + note.h * scale * 0.5;
	}

	function scrollSpeedClamped():Float {
		var sp = parent.scrollSpeed;
		return sp <= 0 ? 1 : sp;
	}

	function updateSelectionVisual() {
		var em = parent.editorMode;
		if (em == null || em.edits == null) {
			if (selectionBox != null && selectionBox.boxActive())
				selectionBox.hideBox();
			if (selectionBounds != null && selectionBounds.boxActive())
				selectionBounds.hideBox();
			if (selBuf != null) {
				try {
					if (selectionBox != null)
						selectionBox.updateIn(selBuf);
					if (selectionBounds != null)
						selectionBounds.updateIn(selBuf);
					selBuf.update();
				} catch (e:Dynamic) {}
			}
			return;
		}
		var edits = em.edits;
		var noteSystem = parent.noteSystem;

		if (marqueeing) {
			selectionBox.setBox(marqueeX0, marqueeY0, marqueeX1, marqueeY1);
		} else if (selectionBox.boxActive()) {
			selectionBox.hideBox();
		}

		if (noteSystem == null || !edits.hasSelection()) {
			if (selectionBounds.boxActive())
				selectionBounds.hideBox();
			try {
				selectionBox.updateIn(selBuf);
				selectionBounds.updateIn(selBuf);
				selBuf.update();
			} catch (e:Dynamic) {}
			return;
		}

		var strumlines = noteSystem.strumlines;
		var renderPos = playheadMs();
		var scrollSpeed = scrollSpeedClamped();

		var winLo = MetaNote.floatToMetaNotePosition(renderPos - 500);
		var winHi = MetaNote.floatToMetaNotePosition(renderPos + 1500);
		var loIdx:Int64 = File.lowerBoundPos(winLo);
		var hiEndIdx:Int64 = File.upperBoundPos(winHi);

		var haveBounds = false;
		var bMinX = 0.0, bMaxX = 0.0, bMinY = 0.0, bMaxY = 0.0;
		var samplesLeft = 256;
		var cmd = selReadCmd;
		final selRangeCount = File.editorSelectionRangeCount();
		for (rangeIdx in 0...selRangeCount) {
			final rLo = File.editorSelectionRangeLo(rangeIdx);
			final rHi = File.editorSelectionRangeHi(rangeIdx);
			var lo = rLo < loIdx ? loIdx : rLo;
			var hi = rHi >= hiEndIdx ? hiEndIdx - 1 : rHi;
			if (lo > hi)
				continue;
			var count = Int64.toInt(hi - lo) + 1;
			var take = count > samplesLeft ? samplesLeft : count;
			if (take <= 0)
				break;
			var step = take > 1 ? Std.int((count - 1) / (take - 1)) : 0;
			for (k in 0...take) {
				var i:Int64 = (k == take - 1) ? hi : lo + step * k;
				File.readCmd(i, cmd);
				var si = NoteSystem.clampLane(cmd.lane, strumlines.length);
				var strumline = strumlines[si];
				if (strumline != null && cmd.index >= 0 && cmd.index < strumline.length && strumline.receptors[cmd.index] != null) {
					var note = strumline.receptors[cmd.index].note;
					var halfW = note.w * strumline.scale * 0.5;
					var cx = note.x + halfW;
					var cy = drawnCenterY(note, strumline, si, cmd.position);
					var halfH = note.h * note.scale * 0.5;
					if (!haveBounds) {
						bMinX = cx - halfW;
						bMaxX = cx + halfW;
						bMinY = cy - halfH;
						bMaxY = cy + halfH;
						haveBounds = true;
					} else {
						if (cx - halfW < bMinX) bMinX = cx - halfW;
						if (cx + halfW > bMaxX) bMaxX = cx + halfW;
						if (cy - halfH < bMinY) bMinY = cy - halfH;
						if (cy + halfH > bMaxY) bMaxY = cy + halfH;
					}
				}
			}
			samplesLeft -= take;
			if (samplesLeft <= 0)
				break;
		}
		if (haveBounds)
			selectionBounds.setBox(bMinX, bMinY, bMaxX, bMaxY);
		else
			selectionBounds.hideBox();

		try {
			selectionBox.updateIn(selBuf);
			selectionBounds.updateIn(selBuf);
			selBuf.update();
		} catch (e:Dynamic) {}
	}

	function hideSelQuads() {
		if (selectionBounds == null)
			return;
		selectionBounds.hideBox();
		try
			selBuf.update()
		catch (e:Dynamic) {}
	}


	function mouseMove(x:Float, y:Float) {
		if (parent.disposed || parent.paused)
			return;
		if (parent.editorMode != null && parent.editorMode.anyPopupOpen()) {
			if (parent.editorMode.instructionsPopup != null
				&& parent.editorMode.instructionsPopup.opened)
				parent.editorMode.instructionsPopup.drag(x, y);
			return;
		}

		var local = toLocal(x, y);
		hoverX = local.x;
		hoverY = local.y;

		if (isDown) {
			if (Math.abs(local.x - downX) > CLICK_SLOP || Math.abs(local.y - downY) > CLICK_SLOP)
				moved = true;
		}

		if (marqueeing && isDown) {
			marqueeX1 = local.x;
			marqueeY1 = local.y;
			if (moved)
				recomputeMarqueeSelection();
			return;
		}

		if (panning && isDown) {
			updatePanFromCursor(local.y);
			return;
		}

		if (markerHolding && heldMarkerId >= 0) {
			if (!holdDragArmed) {
				var dx = local.x - downX;
				var dy = local.y - downY;
				if (dx * dx + dy * dy >= HOLD_DRAG_THRESHOLD_PX * HOLD_DRAG_THRESHOLD_PX)
					holdDragArmed = true;
			}
			if (holdDragArmed)
				updateMarkerDurationFromCursor(local.y);
			updateSquareVisual();
			return;
		}

		if (holdEditing && downNoteId >= 0) {
			if (!holdDragArmed) {
				var dx = local.x - downX;
				var dy = local.y - downY;
				if (dx * dx + dy * dy >= HOLD_DRAG_THRESHOLD_PX * HOLD_DRAG_THRESHOLD_PX)
					holdDragArmed = true;
			}
			if (holdDragArmed)
				updateHoldFromCursor(local.y);
			return;
		}

		detectEventLane(local.x, local.y);
		if (!hoverEventLane) {
			detectHitbox(local.x, local.y);
			if (parent.editorMode != null)
				detectMarkerAt(local.x, local.y);
			else
				hoverMarkerId = -1;
		} else {
			hoverMarkerId = -1;
		}
		updateSquareVisual();
	}


	function updatePanFromCursor(y:Float) {
		haltPlaybackForScroll();

		var scrollSpeed = parent.scrollSpeed;
		if (scrollSpeed <= 0)
			scrollSpeed = 1;

		var intensity = PAN_INTENSITY;
		if (shiftPressed)
			intensity /= SHIFT_SCROLL_DIVISOR;

		var dMs = (parent.downScroll ? 1 : -1) * (y - panStartY) * intensity / scrollSpeed;
		parent.editorMode.seekTo(panStartPos + dMs);

		var nowMs = haxe.Timer.stamp() * 1000;
		var dtMs = nowMs - panLastTimeMs;
		if (dtMs > 0 && panLastTimeMs > 0)
			panVelocityMs = (dMs - panLastDms) / dtMs;
		panLastTimeMs = nowMs;
		panLastDms = dMs;
	}

	var panLastDms:Float = 0;

	function startPanFling() {
		if (Math.abs(panVelocityMs) < 0.02) {
			panFlingMs = 0;
			return;
		}
		panFlingMs = panVelocityMs * 600;
	}

	function cancelPanFling() {
		panFlingMs = 0;
		panVelocityMs = 0;
	}

	function updatePanFling(deltaTime:Float) {
		if (panning || Math.abs(panFlingMs) < 0.5)
			return;
		haltPlaybackForScroll();
		var consume = 1 - Math.pow(0.94, deltaTime / (1000 / 60));
		var step = panFlingMs * consume;
		panFlingMs -= step;
		parent.editorMode.seekTo(parent.editorMode.smoothPosition + step);
		if (Math.abs(panFlingMs) < 0.5)
			panFlingMs = 0;
	}


	function detectEventLane(x:Float, y:Float):Bool {
		hoverEventLane = false;
		hoverEventTimeMs = 0;

		var noteSystem = parent.noteSystem;
		if (noteSystem == null || noteSystem.strumlines.length == 0) {
			return false;
		}
		var strumline = noteSystem.strumlines[0];
		if (strumline.length == 0 || strumline.receptors[0] == null)
			return false;
		var note = strumline.receptors[0].note;
		var laneW = note.w * strumline.scale;
		var cx = eventLaneX();
		if (x < cx - laneW * 0.5 || x > cx + laneW * 0.5)
			return false;

		var anchor = strumline.receptors[0].note;
		hoverEventTimeMs = snapTime(yToTimeMs(y, anchor.y));
		hoverEventLane = true;
		return true;
	}

	function loadEvents() {
		if (eventsLoaded)
			return;
		eventsLoaded = true;
		editorEvents = [];
		var eventsPath = '${chartPath}/eventList.json';
		if (!sys.FileSystem.exists(eventsPath))
			return;
		try {
			var raw = haxe.Json.parse(sys.io.File.getContent(eventsPath));
			if (raw.events == null)
				return;
			for (ev in (raw.events:Array<Dynamic>)) {
				editorEvents.push({
					name: Std.string(ev.evName),
					value1: ev.value1 != null ? Std.string(ev.value1) : "",
					value2: ev.value2 != null ? Std.string(ev.value2) : "",
					time: Std.parseFloat(Std.string(ev.evTime))
				});
			}
		} catch (e:Dynamic) {
			editorEvents = [];
		}
	}

	function saveEvents() {
		editorEvents.sort(function(a, b) {
			if (a.time < b.time)
				return -1;
			if (a.time > b.time)
				return 1;
			return 0;
		});
		var out = {events: [for (ev in editorEvents) {evName: ev.name, value1: ev.value1, value2: ev.value2, evTime: ev.time}]};
		try {
			sys.io.File.saveContent('${chartPath}/eventList.json', haxe.Json.stringify(out, "\t"));
		} catch (e:Dynamic) {
		}
	}

	function addEventAt(timeMs:Float) {
		loadEvents();
		editorEvents.push({name: "Placeholder", value1: "", value2: "", time: timeMs});
		editorEvents.sort(function(a, b) {
			if (a.time < b.time)
				return -1;
			if (a.time > b.time)
				return 1;
			return 0;
		});
		saveEvents();
		Main.current.playScrollSound();
		rebuildEventMarkers();
	}

	function removeEventNear(timeMs:Float):Bool {
		loadEvents();
		var halfStep = parent.editorMode.snapMs * 0.5;
		var found = false;
		var i = editorEvents.length - 1;
		while (i >= 0) {
			if (Math.abs(editorEvents[i].time - timeMs) <= halfStep) {
				editorEvents.splice(i, 1);
				found = true;
			}
			i--;
		}
		if (found) {
			saveEvents();
			Main.current.playScrollSound();
			rebuildEventMarkers();
		}
		return found;
	}

	function rebuildEventMarkers() {
		if (eventMarkerBuf == null)
			return;
		loadEvents();

		for (m in eventMarkers) {
			try
				eventMarkerBuf.removeElement(m)
			catch (e) {}
		}
		eventMarkers = [];

		var noteSystem = parent.noteSystem;
		if (noteSystem == null || noteSystem.strumlines.length == 0)
			return;
		var strumline = noteSystem.strumlines[0];
		if (strumline.length == 0 || strumline.receptors[0] == null)
			return;
		var anchor = strumline.receptors[0].note;
		var cx = eventLaneX();
		var scale = strumline.scale;
		var size = Std.int(SQUARE_SIZE * 0.5 * scale);
		var capacity = eventMarkerBuf.length;

		for (ev in editorEvents) {
			if (eventMarkers.length >= capacity)
				break;
			var y = timeToY(ev.time, anchor.y);
			if (y < -100 || y > Main.INITIAL_HEIGHT + 100)
				continue;
			var m = new RepeatSprite(0, 0, size, size);
			m.x = Std.int(cx - size * 0.5);
			m.y = Std.int(y - size * 0.5);
			m.c = 0xFFE600FF;
			m.c.aF = 0.6;
			m.r = 45;
			eventMarkers.push(m);
			try
				eventMarkerBuf.addElement(m)
			catch (e) {}
		}
		try
			eventMarkerBuf.update()
		catch (e) {}
	}

	function updateHoldFromCursor(y:Float) {
		var strumlines = parent.noteSystem.strumlines;
		if (downStrumline < 0 || downStrumline >= strumlines.length)
			return;
		var strumline = strumlines[downStrumline];
		if (strumline.length == 0)
			return;
		var anchor = strumline.receptors[0].note;

		var cursorMs = yToTimeMs(y, anchor.y);
		setHoldDuration(File.editorHoldDurationFromCursorMs(cursorMs, downTimeMs, parent.editorMode.snapMs));
	}

	function setHoldDuration(dur:Float) {
		if (downNoteId < 0)
			return;

		dur = File.editorClampHoldDurationMs(dur, parent.editorMode.snapMs);
		if (dur == holdDurationMs)
			return;

		if (File.editorNoteType(downNoteId) < 0)
			return;
		if (File.getNote(downNoteId).duration == dur) {
			holdDurationMs = dur;
			return;
		}

		final newId = parent.editorMode.edits.setHoldDurationMs(downNoteId, dur, parent.editorMode.snapMs);
		if (newId < 0)
			return;
		downNoteId = newId;

		holdDurationMs = dur;
		parent.editorMode.onChartEdited();
	}

	function nudgeHoldDuration(steps:Int) {
		if (markerHolding && heldMarkerId >= 0) {
			setMarkerDuration(heldMarkerDurationMs + steps * parent.editorMode.snapMs);
			updateSquareVisual();
			return;
		}
		if (!holdEditing || downNoteId < 0)
			return;
		setHoldDuration(holdDurationMs + steps * parent.editorMode.snapMs);
		updateSquareVisual();
	}

	function retypeHeldNote(penType:Int):Int {
		if (!holdEditing || downNoteId < 0)
			return penType;

		if (penType == File.editorNoteType(downNoteId))
			return penType;
		final newId = parent.editorMode.edits.retypeHeld(downNoteId, penType);
		if (newId < 0)
			return penType;
		downNoteId = newId;
		Main.current.playScrollSound();
		parent.editorMode.onChartEdited();
		return penType;
	}

	static function markerSpans(step:Float, count:Float):Float {
		return count > 1.0 ? (count - 1.0) * step * 1000.0 : 0.0;
	}

	static function markerCountForDuration(durMs:Float, density:Float):Float {
		if (!(density > 0.0))
			return MARKER_MIN_NOTES;
		var c = Math.ffloor((durMs / 1000.0) * density + 0.5);
		if (c < MARKER_MIN_NOTES)
			c = MARKER_MIN_NOTES;
		if (c > MARKER_MAX_NOTES)
			c = MARKER_MAX_NOTES;
		return c;
	}

	static function markerDensityLevelForStep(step:Float):Int {
		var levels = PlayFieldEditorMode.SPAM_DENSITIES;
		if (!(step > 0.0))
			return 5;
		var density = 1.0 / step;
		var best = 0;
		var bestDiff = Math.POSITIVE_INFINITY;
		for (i in 0...levels.length) {
			var diff = Math.abs(levels[i] - density);
			if (diff < bestDiff) {
				bestDiff = diff;
				best = i;
			}
		}
		return best;
	}

	function spamMarkerRect(basePos:Float, index:Int, lane:Int):{x:Float, y:Float, w:Float, h:Float, cx:Float, cy:Float} {
		var noteSystem = parent.noteSystem;
		if (noteSystem == null || noteSystem.strumlines.length == 0)
			return null;
		var strumlines = noteSystem.strumlines;
		var si = NoteSystem.clampLane(lane, strumlines.length);
		if (si < 0 || si >= strumlines.length)
			return null;
		var strumline = strumlines[si];
		if (index < 0 || index >= strumline.length || strumline.receptors[index] == null || strumline.receptors[index].note == null)
			return null;
		var note = strumline.receptors[index].note;
		var luts = noteSystem.movementLUTs;
		var lut = luts != null && si < luts.length && index < luts[si].length ? luts[si][index] : null;
		var scrollSpeed = parent.scrollSpeed;
		if (scrollSpeed <= 0)
			scrollSpeed = 1;
		var timeMs = basePos * 1000.0;
		var d = -(timeMs - playheadMs()) * scrollSpeed;
		if (parent.downScroll)
			d = -d;
		var diff = Std.int(d);
		var drawX = note.x + (lut != null ? lut.lookupX(diff) : 0);
		var drawY = note.y + (lut != null ? lut.lookupY(diff) : diff);
		var drawScale = lut != null && lut.hasExtendedLUT ? lut.lookupScale(diff, note.scale) * note.scale : note.scale;
		var w = note.w * drawScale;
		var h = note.h * drawScale;
		return {x: drawX, y: drawY, w: w, h: h, cx: drawX + w * 0.5, cy: drawY + h * 0.5};
	}

	function detectMarkerAt(x:Float, y:Float):Bool {
		hoverMarkerId = -1;
		var em = parent.editorMode;
		var noteSystem = parent.noteSystem;
		if (em == null || noteSystem == null || hoverStrumline < 0 || hoverLane < 0)
			return false;
		var strumlines = noteSystem.strumlines;
		if (hoverStrumline >= strumlines.length)
			return false;
		var strumline = strumlines[hoverStrumline];
		if (strumline.length == 0 || strumline.receptors[0] == null || strumline.receptors[0].note == null)
			return false;
		var anchor = strumline.receptors[0].note;
		var rawMs = yToTimeMs(y, anchor.y);
		var tol = em.snapMs * 0.5;
		var scrollSpeed = parent.scrollSpeed > 0 ? parent.scrollSpeed : 1.0;
		// Allow the visible head square to be clicked even when the snap
		// tolerance is smaller than the head's time height.
		var cullMs = Math.max(tol * 2.0, (SQUARE_SIZE * 3.0) / Math.max(scrollSpeed, 0.05));
		var count = File.editorSpamCount();
		for (i in 0...count) {
			if (File.editorSpamIndexAt(i) != hoverLane)
				continue;
			var lane = File.editorSpamLaneAt(i);
			if (NoteSystem.clampLane(lane, strumlines.length) != hoverStrumline)
				continue;
			var baseMs = File.editorSpamBasePosAt(i) * 1000.0;
			var step = File.editorSpamStepAt(i);
			var cnt = File.editorSpamCountAt(i);
			var spanMs = markerSpans(step, cnt);
			if (rawMs < baseMs - cullMs || rawMs > baseMs + spanMs + cullMs)
				continue;
			var hit = rawMs >= baseMs - tol && rawMs <= baseMs + spanMs + tol;
			if (!hit) {
				var head = spamMarkerRect(baseMs / 1000.0, File.editorSpamIndexAt(i), lane);
				if (head == null)
					continue;
				var pad = 8.0;
				if (x < head.x - pad || x > head.x + head.w + pad || y < head.y - pad || y > head.y + head.h + pad)
					continue;
			}
			hoverMarkerId = File.editorSpamIdAt(i);
			hoverMarkerBasePos = baseMs / 1000.0;
			hoverMarkerStep = step;
			hoverMarkerDensity = step > 0 ? 1.0 / step : 0;
			hoverMarkerCount = cnt;
			hoverMarkerDurationMs = spanMs;
			hoverMarkerIndex = File.editorSpamIndexAt(i);
			hoverMarkerLane = lane;
			hoverMarkerStrumline = hoverStrumline;
			hoverMarkerType = File.editorSpamTypeAt(i);
			hoverMarkerNoteDur = File.editorSpamDurAt(i);
			return true;
		}
		return false;
	}

	function hasSelectedMarker():Bool {
		return selectedMarkerIds.length > 0;
	}

	function isMarkerSelected(id:Int64):Bool {
		if (id < 0)
			return false;
		for (i in 0...selectedMarkerIds.length) {
			if (selectedMarkerIds[i] == id)
				return true;
		}
		return false;
	}

	function clearSelectedMarkers():Void {
		if (selectedMarkerIds.length > 0)
			selectedMarkerIds.resize(0);
	}

	function selectMarker(id:Int64):Void {
		clearSelectedMarkers();
		if (id >= 0)
			selectedMarkerIds.push(id);
	}

	function toggleMarker(id:Int64):Void {
		if (id < 0)
			return;
		for (i in 0...selectedMarkerIds.length) {
			if (selectedMarkerIds[i] == id) {
				selectedMarkerIds.splice(i, 1);
				return;
			}
		}
		selectedMarkerIds.push(id);
	}

	function deselectMarker(id:Int64):Void {
		for (i in 0...selectedMarkerIds.length) {
			if (selectedMarkerIds[i] == id) {
				selectedMarkerIds.splice(i, 1);
				return;
			}
		}
	}

	function validateSelectedMarker() {
		if (selectedMarkerIds.length == 0)
			return;
		if (parent.editorMode == null) {
			clearSelectedMarkers();
			return;
		}
		var count = File.editorSpamCount();
		var kept:Array<Int64> = [];
		for (id in selectedMarkerIds) {
			for (i in 0...count) {
				if (File.editorSpamIdAt(i) == id) {
					kept.push(id);
					break;
				}
			}
		}
		selectedMarkerIds = kept;
	}

	function deleteSelectedMarkers():Bool {
		if (selectedMarkerIds.length == 0)
			return false;
		var em = parent.editorMode;
		if (em == null) {
			clearSelectedMarkers();
			return false;
		}
		var ids = selectedMarkerIds.copy();
		clearSelectedMarkers();
		if (markerHolding && heldMarkerId >= 0) {
			for (id in ids) {
				if (id == heldMarkerId) {
					markerHolding = false;
					heldMarkerId = -1;
					holdDragArmed = false;
					break;
				}
			}
		}
		var removedAny = false;
		for (id in ids) {
			if (File.editorSpamRemove(id))
				removedAny = true;
		}
		if (!removedAny) {
			em.updateReadout();
			return false;
		}
		hoverMarkerId = -1;
		Main.current.playScrollSound();
		em.onChartEdited();
		em.updateReadout();
		return true;
	}

	function beginHoldMarker(id:Int64, basePos:Float, index:Int, lane:Int, type:Int,
			step:Float, density:Float, count:Float, durationMs:Float, strumlineIdx:Int, noteDur:Float = 0.0) {
		markerHolding = true;
		markerBlocked = false;
		heldMarkerId = id;
		heldMarkerBasePos = basePos;
		heldMarkerIndex = index;
		heldMarkerLane = lane;
		heldMarkerStrumline = strumlineIdx;
		heldMarkerType = type;
		heldMarkerNoteDur = noteDur;
		heldMarkerStep = step;
		heldMarkerDensity = density;
		heldMarkerDensityLevel = markerDensityLevelForStep(step);
		heldMarkerCount = count;
		heldMarkerDurationMs = durationMs;
		holdDragArmed = false;
		holdEditing = false;
		downNoteId = -1;
		downLane = index;
		downStrumline = strumlineIdx;
		downTimeMs = basePos * 1000.0;
		downOnGrid = true;
	}

	function setMarkerDuration(durMs:Float) {
		if (!markerHolding || heldMarkerId < 0)
			return;
		var em = parent.editorMode;
		if (em == null)
			return;
		durMs = File.editorClampHoldDurationMs(durMs, em.snapMs);
		var count = markerCountForDuration(durMs, heldMarkerDensity);
		if (count == heldMarkerCount)
			return;
		if (!File.editorSpamUpdate(heldMarkerId, heldMarkerBasePos, heldMarkerStep, heldMarkerNoteDur, count,
				heldMarkerIndex, heldMarkerType, heldMarkerLane)) {
			if (!markerBlocked) {
				markerBlocked = true;
				em.updateReadout();
			}
			return;
		}
		markerBlocked = false;
		heldMarkerCount = count;
		heldMarkerDurationMs = markerSpans(heldMarkerStep, count);
		em.onChartEdited();
	}

	function updateMarkerDurationFromCursor(y:Float) {
		var noteSystem = parent.noteSystem;
		if (noteSystem == null || heldMarkerStrumline < 0 || heldMarkerStrumline >= noteSystem.strumlines.length)
			return;
		var strumline = noteSystem.strumlines[heldMarkerStrumline];
		if (strumline.length == 0 || strumline.receptors[0] == null || strumline.receptors[0].note == null)
			return;
		var anchor = strumline.receptors[0].note;
		var cursorMs = yToTimeMs(y, anchor.y);
		setMarkerDuration(File.editorHoldDurationFromCursorMs(cursorMs, downTimeMs, parent.editorMode.snapMs));
	}

	function adjustHeldMarkerDensity(notches:Int) {
		if (!markerHolding || heldMarkerId < 0 || notches == 0)
			return;
		var em = parent.editorMode;
		if (em == null)
			return;
		var levels = PlayFieldEditorMode.SPAM_DENSITIES;
		var level = heldMarkerDensityLevel + notches;
		if (level < 0)
			level = 0;
		if (level >= levels.length)
			level = levels.length - 1;
		if (level == heldMarkerDensityLevel)
			return;
		var density = levels[level];
		var step = 1.0 / density;
		var count = markerCountForDuration(heldMarkerDurationMs, density);
		if (!File.editorSpamUpdate(heldMarkerId, heldMarkerBasePos, step, heldMarkerNoteDur, count,
				heldMarkerIndex, heldMarkerType, heldMarkerLane)) {
			if (!markerBlocked) {
				markerBlocked = true;
				em.updateReadout();
			}
			return;
		}
		markerBlocked = false;
		heldMarkerDensityLevel = level;
		heldMarkerDensity = density;
		heldMarkerStep = step;
		heldMarkerCount = count;
		heldMarkerDurationMs = markerSpans(step, count);
		em.spamMarkerDensityLevel = level;
		Main.current.playScrollSound();
		em.onChartEdited();
		em.updateReadout();
	}

	function placeMarker(baseTimeMs:Float, index:Int, lane:Int, type:Int):Int64 {
		var em = parent.editorMode;
		if (em == null || parent.noteSystem == null)
			return -1;
		var density = em.currentSpamDensity();
		var step = 1.0 / density;
		var durMs = em.snapMs * 4.0;
		var count = markerCountForDuration(durMs, density);
		var placeBaseSec = baseTimeMs / 1000.0;
		var placeStep = step;
		var placeDensity = density;
		var placeCount = count;
		var placeDur = 0.0;
		var id = File.editorSpamAdd(placeBaseSec, placeStep, placeDur, placeCount, index, type, lane);
		if (id < 0) {
			durMs = em.snapMs;
			placeCount = markerCountForDuration(durMs, density);
			id = File.editorSpamAdd(placeBaseSec, placeStep, placeDur, placeCount, index, type, lane);
		}
		if (id < 0) {
			placeCount = MARKER_MIN_NOTES;
			id = File.editorSpamAdd(placeBaseSec, placeStep, placeDur, placeCount, index, type, lane);
		}
		if (id < 0) {
			// Clicking inside an existing marker span on another column should
			// create an aligned chord partner, not an unaligned overlap.
			var tol = em.snapMs * 0.5;
			var total = File.editorSpamCount();
			for (i in 0...total) {
				var eb = File.editorSpamBasePosAt(i) * 1000.0;
				var es = File.editorSpamStepAt(i);
				var ec = File.editorSpamCountAt(i);
				if (baseTimeMs < eb - tol || baseTimeMs > eb + markerSpans(es, ec) + tol)
					continue;
				var ed = File.editorSpamDurAt(i);
				var cand = File.editorSpamAdd(eb / 1000.0, es, ed, ec, index, type, lane);
				if (cand < 0)
					continue;
				id = cand;
				placeBaseSec = eb / 1000.0;
				placeStep = es;
				placeDensity = es > 0 ? 1.0 / es : density;
				placeCount = ec;
				placeDur = ed;
				break;
			}
		}
		if (id < 0) {
			markerBlocked = true;
			em.updateReadout();
			return -1;
		}
		markerBlocked = false;
		var strumlineIdx = NoteSystem.clampLane(lane, parent.noteSystem.strumlines.length);
		beginHoldMarker(id, placeBaseSec, index, lane, type, placeStep, placeDensity, placeCount,
			markerSpans(placeStep, placeCount), strumlineIdx, placeDur);
		Main.current.playScrollSound();
		em.onChartEdited();
		em.updateReadout();
		return id;
	}

	function mouseDownMarker(local:{x:Float, y:Float}) {
		var em = parent.editorMode;
		markerBlocked = false;
		isDown = true;
		moved = false;
		downX = local.x;
		downY = local.y;
		panning = false;
		downOnGrid = detectHitbox(local.x, local.y);
		downLane = hoverLane;
		downStrumline = hoverStrumline;
		downTimeMs = hoverTimeMs;
		if (downOnGrid && detectMarkerAt(local.x, local.y) && hoverMarkerId >= 0) {
			if (shiftPressed) {
				toggleMarker(hoverMarkerId);
				if (em != null && em.edits != null) em.edits.clearSelection();
				holdEditing = false;
				downNoteId = -1;
				updateSquareVisual();
				return;
			}
			selectMarker(hoverMarkerId);
			if (em != null && em.edits != null) em.edits.clearSelection();
			beginHoldMarker(hoverMarkerId, hoverMarkerBasePos, hoverMarkerIndex, hoverMarkerLane,
				hoverMarkerType, hoverMarkerStep, hoverMarkerDensity, hoverMarkerCount,
				hoverMarkerDurationMs, hoverMarkerStrumline, hoverMarkerNoteDur);
			updateSquareVisual();
			return;
		}
		if (downOnGrid && em != null) {
			var placed = placeMarker(downTimeMs, downLane, downStrumline, em.notetype);
			if (placed >= 0) {
				selectMarker(placed);
				if (em.edits != null) em.edits.clearSelection();
			}
			updateSquareVisual();
			return;
		}
		downOnGrid = false;
		haltPlaybackForScroll();
		panning = true;
		panFlingMs = 0;
		panVelocityMs = 0;
		panLastTimeMs = 0;
		panLastDms = 0;
		panStartPos = em.smoothPosition;
		panStartY = local.y;
		updateSquareVisual();
	}

	function mouseDown(x:Float, y:Float, button:MouseButton) {
		if (parent.disposed || parent.paused)
			return;

		var em = parent.editorMode;

		var localTri = toLocal(x, y);
		var onBackground = !detectEventLane(localTri.x, localTri.y) && !detectHitbox(localTri.x, localTri.y);
		if (button == MouseButton.LEFT && em != null && !em.anyPopupOpen() && onBackground) {
			var nowMs = haxe.Timer.stamp() * 1000;
			var withinSlop = Math.abs(x - tripleLastX) <= 64 && Math.abs(y - tripleLastY) <= 64;
			if (nowMs - tripleLastMs <= 250 && withinSlop) {
				tripleClicks++;
				if (tripleClicks >= 3) {
					tripleClicks = 0;
					tripleLastMs = 0;
					if (em.instructionsPopup != null)
						em.instructionsPopup.toggle();
					return;
				}
			} else {
				tripleClicks = 1;
			}
			tripleLastMs = nowMs;
			tripleLastX = x;
			tripleLastY = y;
		} else if (button == MouseButton.LEFT) {
			tripleClicks = 0;
		}

		if (em != null && em.exitPopup != null && em.exitPopup.opened) {
			if (button == MouseButton.LEFT)
				em.exitPopup.click(x, y);
			tripleClicks = 0;
			return;
		}
		if (em != null && em.instructionsPopup != null && em.instructionsPopup.opened) {
			if (button == MouseButton.LEFT)
				em.instructionsPopup.click(x, y);
			tripleClicks = 0;
			return;
		}

		var local = toLocal(x, y);

		if (detectEventLane(local.x, local.y)) {
			if (button == MouseButton.LEFT)
				addEventAt(hoverEventTimeMs);
			else if (button == MouseButton.RIGHT)
				removeEventNear(hoverEventTimeMs);
			return;
		}

		if (button == MouseButton.LEFT && ctrlPressed && em != null && em.edits != null) {
			isDown = true;
			moved = false;
			marqueeing = true;
			marqueeAdditive = shiftPressed;
			downX = local.x;
			downY = local.y;
			marqueeX0 = local.x;
			marqueeY0 = local.y;
			marqueeX1 = local.x;
			marqueeY1 = local.y;
			if (!marqueeAdditive) {
				em.edits.clearSelection();
				clearSelectedMarkers();
			}
			haltPlaybackForScroll();
			return;
		}

		if (button == MouseButton.LEFT && em != null && em.spamMarkerMode) {
			mouseDownMarker(local);
			return;
		}

		if (button == MouseButton.LEFT) {
			isDown = true;
			moved = false;
			downX = local.x;
			downY = local.y;
			panning = false;
			downOnGrid = detectHitbox(local.x, local.y);
			downLane = hoverLane;
			downStrumline = hoverStrumline;
			downTimeMs = hoverTimeMs;
			if (downOnGrid && em != null && detectMarkerAt(local.x, local.y) && hoverMarkerId >= 0) {
				if (shiftPressed)
					toggleMarker(hoverMarkerId);
				else
					selectMarker(hoverMarkerId);
				if (em.edits != null) em.edits.clearSelection();
				holdEditing = false;
				downNoteId = -1;
				updateSquareVisual();
				return;
			}
			clearSelectedMarkers();
			if (shiftPressed && downOnGrid && em != null && em.edits != null) {
				var id = findNoteNear(downLane, downStrumline, downTimeMs);
				if (id >= 0) {
					em.edits.toggleSelected(id);
					em.updateReadout();
					return;
				}
			}
			downNoteId = downOnGrid ? findNoteAt(downLane, downStrumline, downTimeMs) : -1;
			var pressedExisting = downNoteId >= 0;
			if (downNoteId < 0 && downOnGrid) {
				var id = parent.editorMode.edits.recordAddNote(MetaNote.floatToMetaNotePosition(downTimeMs), 0, downLane, parent.editorMode.notetype, downStrumline);
				if (id >= 0) {
					downNoteId = id;
					Main.current.playScrollSound();
					parent.editorMode.onChartEdited();
				}
			}
			if (pressedExisting) {
				var picked = File.editorNoteType(downNoteId);
				if (picked != parent.editorMode.notetype) {
					parent.editorMode.notetype = picked;
					parent.editorMode.updateReadout();
				}
			}
			holdEditing = downNoteId >= 0;
			holdDragArmed = false;
			if (holdEditing) {
				holdDurationMs = File.getNote(downNoteId).duration;
			} else if (!downOnGrid) {
				haltPlaybackForScroll();
				panning = true;
				panFlingMs = 0;
				panVelocityMs = 0;
				panLastTimeMs = 0;
				panLastDms = 0;
				panStartPos = parent.editorMode.smoothPosition;
				panStartY = local.y;
			}
			updateSquareVisual();
		}
	}

	function mouseUp(x:Float, y:Float, button:MouseButton) {
		if (parent.disposed || parent.paused)
			return;
		if (parent.editorMode != null && parent.editorMode.anyPopupOpen()) {
			if (parent.editorMode.instructionsPopup != null
				&& parent.editorMode.instructionsPopup.opened)
				parent.editorMode.instructionsPopup.release(x, y);
			return;
		}

		if (button == MouseButton.LEFT) {
			if (!isDown)
				return;
			isDown = false;

			if (marqueeing) {
				marqueeing = false;
				if (parent.editorMode != null && parent.editorMode.edits != null) {
					if (!moved) {
						parent.editorMode.edits.clearSelection();
						clearSelectedMarkers();
					}
					parent.editorMode.updateReadout();
				}
				var localM = toLocal(x, y);
				detectHitbox(localM.x, localM.y);
				updateSquareVisual();
				return;
			}

			if (markerHolding) {
				markerHolding = false;
				markerBlocked = false;
				heldMarkerId = -1;
				holdDragArmed = false;
				downOnGrid = false;
				downLane = -1;
				downStrumline = -1;
				downNoteId = -1;
				holdEditing = false;
				panning = false;
				var localMkr = toLocal(x, y);
				detectEventLane(localMkr.x, localMkr.y);
				if (!hoverEventLane) {
					detectHitbox(localMkr.x, localMkr.y);
					if (parent.editorMode != null)
						detectMarkerAt(localMkr.x, localMkr.y);
				}
				updateSquareVisual();
				if (parent.editorMode != null)
					parent.editorMode.updateReadout();
				return;
			}

			var wasHoldEdit = holdEditing;
			var noteId = downNoteId;
			downOnGrid = false;
			downLane = -1;
			downStrumline = -1;
			downNoteId = -1;
			holdEditing = false;
			holdDragArmed = false;
			var wasPan = panning;
			if (panning)
				startPanFling();
			panning = false;
			if (wasPan && !moved && parent.editorMode != null && parent.editorMode.edits != null)
				parent.editorMode.edits.clearSelection();
			if (!shiftPressed && !ctrlPressed && !moved
				&& parent.editorMode != null && parent.editorMode.edits != null
				&& parent.editorMode.edits.hasSelection())
				parent.editorMode.edits.clearSelection();

			if (wasHoldEdit)
				heldNoopRelease(noteId, holdDurationMs);

			var local = toLocal(x, y);
			detectHitbox(local.x, local.y);
			updateSquareVisual();
			return;
		}

		if (button == MouseButton.RIGHT) {
			var local = toLocal(x, y);
			var acted = false;
			if (detectEventLane(local.x, local.y)) {
				acted = removeEventNear(hoverEventTimeMs);
			}
			if (!acted && parent.editorMode != null) {
				if (detectHitbox(local.x, local.y) && detectMarkerAt(local.x, local.y) && hoverMarkerId >= 0) {
					var removedId = hoverMarkerId;
					if (File.editorSpamRemove(removedId)) {
						deselectMarker(removedId);
						Main.current.playScrollSound();
						parent.editorMode.onChartEdited();
					}
					hoverMarkerId = -1;
					updateSquareVisual();
					parent.editorMode.updateReadout();
					return;
				}
			}
			if (!acted && detectHitbox(local.x, local.y) && hoverLane >= 0) {
				var ids = findNotesNear(hoverLane, hoverStrumline, hoverTimeMs);
				if (ids.length > 0 && parent.editorMode.edits.removeNotesByIds(ids) > 0) {
					Main.current.playScrollSound();
					parent.editorMode.onChartEdited();
					acted = true;
				}
			}
			if (!acted && parent.editorMode != null && parent.editorMode.edits != null
				&& !shiftPressed && !ctrlPressed
				&& parent.editorMode.edits.hasSelection()) {
				parent.editorMode.edits.clearSelection();
				parent.editorMode.updateReadout();
			}
			updateSquareVisual();
		}
	}

	function heldNoopRelease(noteId:Int64, finalDuration:Float) {
	}

	function mouseWheel(deltaX:Float, deltaY:Float, mode:MouseWheelMode) {
		if (parent.disposed || parent.paused)
			return;
		if (parent.editorMode != null && parent.editorMode.anyPopupOpen())
			return;

		haltPlaybackForScroll();

		var notches = -Math.floor(deltaY);
		if (markerHolding && notches == 0 && deltaY != 0)
			notches = deltaY < 0 ? 1 : -1;
		if (notches == 0)
			return;

		if (markerHolding && heldMarkerId >= 0) {
			adjustHeldMarkerDensity(notches);
			return;
		}

		if (holdEditing && downNoteId >= 0) {
			setHoldDuration(holdDurationMs + notches * parent.editorMode.snapMs);
			return;
		}

		var seek = WHEEL_SEEK_MS * (ctrlPressed ? CTRL_SEEK_MULT : 1.0);
		if (shiftPressed)
			seek /= SHIFT_SCROLL_DIVISOR;
		panFlingMs = 0;
		parent.editorMode.seekTo(parent.songPosition + notches * seek);
	}

	function haltPlaybackForScroll() {
		var em = parent.editorMode;
		if (em != null && em.playing)
			em.togglePlayback();
	}


	function updateSquareVisual() {
		if (square == null || parent.noteSystem == null)
			return;

		var editorMode = parent.editorMode;
		var markerMode = editorMode != null && editorMode.spamMarkerMode;
		var showHeld = isDown && downOnGrid && downLane >= 0 && !markerHolding;
		var lane = showHeld ? downLane : hoverLane;
		var strumlineIdx = showHeld ? downStrumline : hoverStrumline;
		var timeMs = showHeld ? downTimeMs : hoverTimeMs;

		if (markerHolding) {
			square.w = 0;
			square.h = 0;
			holdTail.w = 0;
			holdTail.h = 0;
			if (eventGhost != null)
				eventGhost.w = 0;
		} else if (lane < 0 || strumlineIdx < 0) {
			square.w = 0;
			square.h = 0;
			holdTail.w = 0;
			holdTail.h = 0;
		} else {
			var strumlines = parent.noteSystem.strumlines;
			if (strumlineIdx >= strumlines.length)
				return;
			var strumline = strumlines[strumlineIdx];
			if (lane >= strumline.length)
				return;
			var receptor = strumline.receptors[lane];
			var note = receptor.note;
			var size = Std.int(SQUARE_SIZE * strumline.scale);

			var noteSystem = parent.noteSystem;
			var lut = noteSystem.movementLUTs[strumlineIdx][lane];
			if (lut == null)
				return;
			var scrollSpeed = parent.scrollSpeed;
			if (scrollSpeed <= 0)
				scrollSpeed = 1;
			var d = -(timeMs - playheadMs()) * scrollSpeed;
			if (parent.downScroll)
				d = -d;
			var diff = Std.int(d);
			var drawX = note.x + lut.lookupX(diff);
			var drawY = note.y + lut.lookupY(diff);
			var drawScale = lut.hasExtendedLUT ? lut.lookupScale(diff, note.scale) * note.scale : note.scale;
			var drawW = note.w * drawScale;
			var drawH = note.h * drawScale;
			var cx = drawX + drawW * 0.5;
			var cy = drawY + drawH * 0.5;

			if (holdEditing && isDown) {
				square.w = 0;
				square.h = 0;

				var stretch = holdDurationMs * parent.scrollSpeed;
				var barY = cy + (parent.downScroll ? -stretch : stretch);
				var barW = Std.int(Math.max(drawW * 0.44, 4));
				var y0 = Std.int(Math.min(cy, barY));
				var y1 = Std.int(Math.max(cy, barY));

				holdTail.w = barW;
				holdTail.h = Std.int(Math.max(y1 - y0, 0));
				holdTail.x = Std.int(cx - barW * 0.5);
				holdTail.y = y0;
				holdTail.c = 0xFF0000FF;
				holdTail.c.aF = 0.4;
			} else {
				holdTail.w = 0;
				holdTail.h = 0;

				square.w = size;
				square.h = size;
				square.x = Std.int(cx - size * 0.5);
				square.y = Std.int(cy - size * 0.5);
				square.r = 45;

				if (!showHeld && hoverMarkerId >= 0) {
					square.w = 0;
					square.h = 0;
				} else if (markerMode) {
					square.c = 0xFF8000FF;
					square.c.aF = showHeld ? 0.18 : 0.35;
				} else {
					var hasClip = editorMode != null && editorMode.edits != null && editorMode.edits.hasClipboard();
					var occupied = showHeld ? findNoteNear(lane, strumlineIdx, timeMs) >= 0 : hoverOccupied;
					if (occupied) {
						square.c = 0xFF0000FF;
					} else if (hasClip) {
						square.c = 0x1B1B8CFF;
					} else {
						square.c = 0x00FF00FF;
					}
					square.c.aF = showHeld ? 0.18 : 0.35;
				}
			}
		}

		if (squareBuf != null) {
			try {
				squareBuf.updateElement(square);
				squareBuf.updateElement(holdTail);
				squareBuf.update();
			} catch (e) {}
		}

		if (eventGhost != null && parent.noteSystem != null && parent.noteSystem.strumlines.length > 0) {
			var strumline = parent.noteSystem.strumlines[0];
			if (strumline.length > 0 && strumline.receptors[0] != null) {
				var scale = strumline.scale;
				var size = Std.int(SQUARE_SIZE * scale);
				eventGhost.w = size;
				eventGhost.h = size;
				eventGhost.x = Std.int(eventLaneX() - size * 0.5);
				eventGhost.y = Std.int((Main.INITIAL_HEIGHT - size) * 0.5);
				eventGhost.c = hoverEventLane ? 0xB880FFFF : 0x8000FFFF;
				eventGhost.c.aF = hoverEventLane ? 0.6 : 0.35;
				if (squareBuf != null) {
					try {
						squareBuf.updateElement(eventGhost);
					} catch (e) {}
				}
			}
		}
		updateSpamMarkerLabel();
	}

	function ensureSpamMarkerSprite(index:Int):RepeatSprite {
		while (spamMarkerSprites.length <= index) {
			if (spamMarkerSprites.length >= SPAM_MARKER_SPRITES)
				return null;
			var spr = new RepeatSprite(0, 0, 0, 0);
			spr.c = 0xFF00FFFF;
			spr.c.aF = 0.7;
			try {
				spamMarkerBuf.addElement(spr);
			} catch (e:Dynamic) {
				return null;
			}
			spamMarkerSprites.push(spr);
		}
		return spamMarkerSprites[index];
	}

	// Draw compact placeholder markers in the editor: a head at basePos and a
	// tail for the marker's time span. The editor note stream never expands
	// the marker's notes, so drawing this never costs notes.Count allocations.
	function rebuildSpamMarkers() {
		if (spamMarkerBuf == null)
			return;
		var used = 0;
		var editorMode = parent.editorMode;
		var noteSystem = parent.noteSystem;
		if (editorMode != null && noteSystem != null && noteSystem.strumlines.length > 0) {
			var markerMode = editorMode.spamMarkerMode;
			var markerCount = File.editorSpamCount();
			var drawn = 0;
			for (i in 0...markerCount) {
				if (drawn >= SPAM_MARKER_MAX_VISIBLE)
					break;
				var basePos = File.editorSpamBasePosAt(i);
				var step = File.editorSpamStepAt(i);
				var cnt = File.editorSpamCountAt(i);
				var index = File.editorSpamIndexAt(i);
				var lane = File.editorSpamLaneAt(i);
				var id = File.editorSpamIdAt(i);
				var spanSec = markerSpans(step, cnt) / 1000.0;
				var head = spamMarkerRect(basePos, index, lane);
				if (head == null)
					continue;
				var end = spamMarkerRect(basePos + spanSec, index, lane);
				var endY = end != null ? end.cy : head.cy;
				if (Math.max(head.cy, endY) < -120 || Math.min(head.cy, endY) > Main.INITIAL_HEIGHT + 120)
					continue;
				var selected = isMarkerSelected(id) || (markerHolding && heldMarkerId == id);
				var hovered = hoverMarkerId == id;
				var si = NoteSystem.clampLane(lane, noteSystem.strumlines.length);
				var noteScale = si >= 0 && si < noteSystem.strumlines.length ? noteSystem.strumlines[si].scale : 1.0;
				var headSize = Std.int(Math.max(SQUARE_SIZE * noteScale * 0.85, 10));
				var tailW = Std.int(Math.max(head.w * 0.44, 4));
				var y0 = Std.int(Math.min(head.cy, endY));
				var y1 = Std.int(Math.max(head.cy, endY));
				var alpha = markerMode ? 1.0 : 0.55;
				var tail = ensureSpamMarkerSprite(used++);
				if (tail == null)
					break;
				tail.x = Std.int(head.cx - tailW * 0.5);
				tail.y = y0;
				tail.w = tailW;
				tail.h = Std.int(Math.max(y1 - y0, 0));
				tail.r = 0;
				tail.c = selected ? 0xFFFFFFFF : (hovered ? 0xFFE600FF : 0xFF00FFFF);
				tail.c.aF = 0.3 * alpha;
				var spr = ensureSpamMarkerSprite(used++);
				if (spr == null)
					break;
				spr.x = Std.int(head.cx - headSize * 0.5);
				spr.y = Std.int(head.cy - headSize * 0.5);
				spr.w = headSize;
				spr.h = headSize;
				spr.r = 45;
				spr.c = selected ? 0xFFFFFFFF : (hovered ? 0xFFE600FF : 0xFF00FFFF);
				spr.c.aF = 0.8 * alpha;
				drawn++;
			}
		}
		for (k in used...spamMarkerSprites.length) {
			var spr = spamMarkerSprites[k];
			spr.w = 0;
			spr.h = 0;
		}
		try {
			for (spr in spamMarkerSprites)
				spamMarkerBuf.updateElement(spr);
			spamMarkerBuf.update();
		} catch (e:Dynamic) {}
	}

	function updateSpamMarkerLabel() {
		if (markerDensityText == null)
			return;
		var em = parent.editorMode;
		if (em == null || !em.spamMarkerMode) {
			if (markerDensityText.text != "")
				markerDensityText.text = "";
			markerDensityText.alpha = 0;
			return;
		}
		var density = em.currentSpamDensity();
		var count = 0.0;
		var anchorPos = -1.0;
		var anchorIndex = -1;
		var anchorLane = -1;
		if (markerHolding && heldMarkerId >= 0) {
			density = heldMarkerDensity;
			count = heldMarkerCount;
			anchorPos = heldMarkerBasePos;
			anchorIndex = heldMarkerIndex;
			anchorLane = heldMarkerLane;
		} else if (hoverMarkerId >= 0) {
			density = hoverMarkerDensity;
			count = hoverMarkerCount;
			anchorPos = hoverMarkerBasePos;
			anchorIndex = hoverMarkerIndex;
			anchorLane = hoverMarkerLane;
		}
		var durationMs = 0.0;
		if (markerHolding && heldMarkerId >= 0)
			durationMs = heldMarkerDurationMs;
		else if (hoverMarkerId >= 0)
			durationMs = hoverMarkerDurationMs;
		var label = 'density: ${PlayFieldEditorMode.formatGroupedNumber(density)}/s';
		if (count > 0)
			label += ' | notes: ${PlayFieldEditorMode.formatGroupedNumber(count)}';
		if (durationMs > 0)
			label += ' | dur: ${PlayFieldEditorMode.formatGroupedNumber(durationMs)}ms';
		if (markerBlocked)
			label += ' | blocked';
		markerDensityText.text = label;
		markerDensityText.alpha = 1;
		var rect = anchorPos >= 0 ? spamMarkerRect(anchorPos, anchorIndex, anchorLane) : null;
		if (rect != null) {
			markerDensityText.x = rect.x + rect.w + 8;
			markerDensityText.y = rect.y;
			if (markerDensityText.x + markerDensityText.width > Main.INITIAL_WIDTH - 8)
				markerDensityText.x = Math.max(8, rect.x - markerDensityText.width - 8);
		} else {
			markerDensityText.x = Math.max(8, Math.min(hoverX + 16, Main.INITIAL_WIDTH - markerDensityText.width - 8));
			markerDensityText.y = Math.max(8, Math.min(hoverY + 16, Main.INITIAL_HEIGHT - markerDensityText.height - 8));
		}
		if (markerDensityText.y < 8)
			markerDensityText.y = 8;
		if (markerDensityText.y + markerDensityText.height > Main.INITIAL_HEIGHT - 8)
			markerDensityText.y = Main.INITIAL_HEIGHT - markerDensityText.height - 8;
	}


	function updateGridVisual() {
		var em = parent.editorMode;
		var alpha = em != null ? em.gridAlpha : 0;
		if (alpha <= 0) {
			if (gridActive)
				hideGrid();
			return;
		}

		var conductor = Main.conductor;
		var noteSystem = parent.noteSystem;
		if (conductor == null || noteSystem == null || noteSystem.strumlines.length == 0) {
			if (gridActive)
				hideGrid();
			return;
		}

		if (!gridActive) {
			var wanted = GRID_MAX_ROWS * noteSystem.strumlines.length;
			while (gridLines.length < wanted) {
				var line = new RepeatSprite(0, 0, 0, 0);
				line.c.setFloatRGB(0.4, 0.55, 1.0);
				line.c.aF = 0;
				line.c.luminanceF = 0;
				gridLines.push(line);
				gridBuf.addElement(line);
			}
			gridActive = true;
		}

		var renderPos = playheadMs();
		var scrollSpeed = parent.scrollSpeed;
		if (scrollSpeed <= 0)
			scrollSpeed = 1;

		var s0 = Math.floor(conductor.stepAt(renderPos - 400));
		var s1 = Math.ceil(conductor.stepAt(renderPos + 1400));
		if (s1 - s0 > GRID_MAX_ROWS)
			s1 = s0 + GRID_MAX_ROWS;

		if (gridActive && renderPos == gridLastPos && scrollSpeed == gridLastSpeed && alpha == gridLastAlpha)
			return;
		gridLastPos = renderPos;
		gridLastSpeed = scrollSpeed;
		gridLastAlpha = alpha;

		for (si in 0...noteSystem.strumlines.length) {
			var strumline = noteSystem.strumlines[si];
			if (strumline.length == 0)
				continue;
			var first = strumline.receptors[0];
			var last = strumline.receptors[strumline.length - 1];
			if (first == null || last == null || first.note == null || last.note == null)
				continue;

			var x0 = Std.int(first.note.x);
			var fullW = Std.int((last.note.x + last.note.w * strumline.scale) - x0);

			var lut = noteSystem.movementLUTs[si][0];
			var baseY = first.note.y;

			for (k in 0...GRID_MAX_ROWS) {
				var line = gridLines[si * GRID_MAX_ROWS + k];
				var stepIdx = s0 + k;
				if (k >= s1 - s0) {
					line.w = 0;
					continue;
				}

				var timeMs = conductor.stepTime(stepIdx);
				var d = -(timeMs - renderPos) * scrollSpeed;
				if (parent.downScroll)
					d = -d;
				var y = lut != null ? baseY + lut.lookupY(Std.int(d)) : baseY + Std.int(d);

				var beatCoord = conductor.beatAt(timeMs);
				var isBeat = Math.abs(beatCoord - Math.round(beatCoord)) < 0.05;

				line.x = x0;
				line.y = Std.int(y);
				line.w = fullW;
				line.h = isBeat ? 3 : 2;
				if (isBeat) {
					line.c.setFloatRGB(1, 1, 1);
					line.c.aF = alpha;
					line.c.luminanceF = alpha;
				} else {
					line.c.setFloatRGB(0.4, 0.55, 1.0);
					line.c.aF = alpha * 0.45;
					line.c.luminanceF = alpha * 0.45;
				}
			}
		}

		try {
			for (line in gridLines)
				gridBuf.updateElement(line);
			gridBuf.update();
		} catch (e) {}
	}

	function hideGrid() {
		if (!gridActive)
			return;
		gridActive = false;
		for (line in gridLines) {
			try
				gridBuf.removeElement(line)
			catch (e) {}
		}
		gridLines.resize(0);
		try
			gridBuf.update()
		catch (e) {}
	}


	var lastMarkerRebuildPos:Float = -1e9;

	function update(deltaTime:Float = 16.6) {
		if (parent.disposed)
			return;

		updatePanFling(deltaTime);

		var renderPos = parent.playfieldEditorMode && parent.editorMode != null ? parent.editorMode.smoothPosition : parent.songPosition;
		if (Math.abs(renderPos - lastMarkerRebuildPos) > parent.editorMode.snapMs) {
			lastMarkerRebuildPos = renderPos;
			rebuildEventMarkers();
		}

		updateGridVisual();

		updateSelectionVisual();

		if (markerHolding) {
			rebuildSpamMarkers();
			updateSquareVisual();
			return;
		}
		if (holdEditing) {
			updateSquareVisual();
			return;
		}
		if (hoverLane >= 0 || hoverEventLane || (isDown && downOnGrid))
			detectHitbox(hoverX, hoverY);
		if (parent.editorMode != null) {
			if (hoverLane >= 0 && !hoverEventLane)
				detectMarkerAt(hoverX, hoverY);
			else
				hoverMarkerId = -1;
		}
		validateSelectedMarker();
		rebuildSpamMarkers();
		updateSquareVisual();
	}

	function attach() {
		if (!gridProg.isIn(display))
			display.addProgram(gridProg);
		if (!selProg.isIn(display))
			display.addProgram(selProg);
		if (!squareProg.isIn(display))
			display.addProgram(squareProg);
		if (!eventMarkerProg.isIn(display))
			display.addProgram(eventMarkerProg);
		if (!spamMarkerProg.isIn(display))
			display.addProgram(spamMarkerProg);
		markerDensityText.addProgram();
		square.w = 0;
		square.h = 0;
		holdTail.w = 0;
		holdTail.h = 0;
		selectionBox.hideBox();
		selectionBounds.hideBox();
		squareBuf.addElement(square);
		squareBuf.addElement(holdTail);
		squareBuf.addElement(eventGhost);
		selectionBox.addToBuffer(selBuf);
		selectionBounds.addToBuffer(selBuf);
		try {
			squareBuf.updateElement(square);
			squareBuf.updateElement(holdTail);
			squareBuf.updateElement(eventGhost);
			squareBuf.update();
			selectionBox.updateIn(selBuf);
			selectionBounds.updateIn(selBuf);
			selBuf.update();
		} catch (e) {}
		addEvents();
		var window = Application.current.window;
		if (window != null)
			window.cursor = MouseCursor.ARROW;
	}

	function detach() {
		removeEvents();
		hideGrid();
		hideSelQuads();
		markerDensityText.removeProgram();
		for (m in spamMarkerSprites)
			try spamMarkerBuf.removeElement(m) catch (e:Dynamic) {}
		try {
			squareBuf.removeElement(square);
			squareBuf.removeElement(holdTail);
			squareBuf.removeElement(eventGhost);
			selectionBox.removeFromBuffer(selBuf);
			selectionBounds.removeFromBuffer(selBuf);
		} catch (e) {}
		for (m in eventMarkers) {
			try
				eventMarkerBuf.removeElement(m)
			catch (e) {}
		}
		eventMarkers = [];
		if (squareProg.isIn(display))
			display.removeProgram(squareProg);
		if (eventMarkerProg.isIn(display))
			display.removeProgram(eventMarkerProg);
		if (spamMarkerProg.isIn(display))
			display.removeProgram(spamMarkerProg);
		if (selProg.isIn(display))
			display.removeProgram(selProg);
		if (gridProg.isIn(display))
			display.removeProgram(gridProg);
	}

	function dispose() {
		detach();
		square = null;
		holdTail = null;
		eventGhost = null;
		selectionBox = null;
		selectionBounds = null;
		if (squareBuf != null) {
			try
				squareBuf.clear()
			catch (e) {}
			squareBuf = null;
		}
		if (eventMarkerBuf != null) {
			try
				eventMarkerBuf.clear()
			catch (e) {}
			eventMarkerBuf = null;
		}
		if (spamMarkerBuf != null) {
			try
				spamMarkerBuf.clear()
			catch (e) {}
			spamMarkerBuf = null;
		}
		if (markerDensityText != null) {
			markerDensityText.dispose();
			markerDensityText = null;
		}
		if (gridBuf != null) {
			try
				gridBuf.clear()
			catch (e) {}
			gridBuf = null;
		}
		if (selBuf != null) {
			try
				selBuf.clear()
			catch (e) {}
			selBuf = null;
		}
		squareProg = null;
		eventMarkerProg = null;
		spamMarkerProg = null;
		gridProg = null;
		selProg = null;
	}
}
