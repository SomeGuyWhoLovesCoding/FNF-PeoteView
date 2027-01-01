package gameplay;

import lime.ui.KeyCode;
import lime.ui.KeyModifier;
import lime.ui.MouseButton;
import lime.ui.MouseCursor;
import lime.ui.MouseWheelMode;
import sprites.text.Text;
import underlying.rhythm.BPMChangeArray;
using StringTools;

typedef EditorEvent = {
	name:String,
	value1:String,
	value2:String,
	time:Float,
	id:Int
};

typedef EditorEventSnapshot = {
	var events:Array<EditorEvent>;
	var nextId:Int;
}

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

	var editorEvents:Array<EditorEvent> = [];
	var eventMarkerIds:Array<Int> = [];
	var nextEventId:Int = 1;
	var hoverEventLane:Bool = false;
	var hoverEventTimeMs:Float = 0;
	var hoverEventMarker:Int = -1;
	var hoverEventMarkerTimeMs:Float = 0;
	var eventPressActive:Bool = false;
	var eventDragging:Bool = false;
	var eventPressMarker:Int = -1;
	var eventPressId:Int = -1;
	var eventPressDownX:Float = 0;
	var eventPressDownY:Float = 0;
	var eventDragIds:Array<Int> = [];
	var eventDragOffsets:Array<Float> = [];
	var eventDragBefore:EditorEventSnapshot = null;
	var eventDragChanged:Bool = false;
	var eventDragCursorY:Float = 0;
	var eventsLoaded:Bool = false;
	var chartPath:String = "";

	var eventMarkerBuf:Buffer<RepeatSprite>;
	var eventMarkerProg:CustomProgram;
	var eventMarkers:Array<RepeatSprite> = [];
	var eventMarkerTimes:Array<Float> = [];
	var eventMarkerLabels:Array<String> = [];
	var eventLabels:Array<Text> = [];
	static inline var EVENT_MAX_LABELS:Int = 32;
	static inline var EVENT_GAP_PX:Float = 30.0;
	static inline var EVENT_MAX_MARKERS:Int = 256;
	/** Events within this many ms of each other are one chained event object. */
	static inline var EVENT_CHAIN_TOLERANCE:Float = 0.5;

	/** Full width of all strumlines together: {left, right} in display pixels. */
	function strumlineSpan():Null<{left:Float, right:Float}> {
		var noteSystem = parent.noteSystem;
		if (noteSystem == null || noteSystem.strumlines.length == 0)
			return null;
		var left = Math.POSITIVE_INFINITY;
		var right = Math.NEGATIVE_INFINITY;
		for (strumline in noteSystem.strumlines) {
			if (strumline == null || strumline.length == 0)
				continue;
			for (receptor in strumline.receptors) {
				if (receptor == null || receptor.note == null)
					continue;
				var nx = receptor.note.x;
				var nw = receptor.note.w * strumline.scale;
				if (nx < left) left = nx;
				if (nx + nw > right) right = nx + nw;
			}
		}
		if (left == Math.POSITIVE_INFINITY)
			return null;
		return {left: left, right: right};
	}

	/** Size of one event object (square). */
	function eventObjectSize():Int {
		var noteSystem = parent.noteSystem;
		if (noteSystem == null || noteSystem.strumlines.length == 0)
			return SQUARE_SIZE;
		var strumline = noteSystem.strumlines[0];
		var scale = strumline != null ? strumline.scale : 1.0;
		var size = Std.int(SQUARE_SIZE * 0.5 * scale);
		return size < 1 ? 1 : size;
	}

	/** Centre X of the event lane: the event object sits 30px left of the total strumline left. */
	function eventLaneX():Float {
		var span = strumlineSpan();
		if (span == null)
			return 0;
		var size = eventObjectSize();
		return span.left - EVENT_GAP_PX - size * 0.5;
	}
	var square:RepeatSprite;
	var holdTail:RepeatSprite;
	var squareBuf:Buffer<RepeatSprite>;
	var squareProg:CustomProgram;
	var gridLines:Array<RepeatSprite> = [];
	var gridBuf:Buffer<RepeatSprite>;
	var gridProg:CustomProgram;
	var gridActive:Bool = false;
	var selReadCmd:MetaNoteCmd = new MetaNoteCmd();

	var gridLastPos:Float = Math.NaN;
	var gridLastSpeed:Float = 0;
	var gridLastAlpha:Float = -1;
	var gridLastStep:Float = -1;
	var gridLastMeasure:Float = -1;
	var gridLastVersion:Int = -1;
	static inline var GRID_MAX_ROWS:Int = 256;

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
		square = new RepeatSprite(0, 0, SQUARE_SIZE, SQUARE_SIZE);
		square.c = 0x00FF00FF;
		square.c.aF = 0.35;
		square.r = 45;
		holdTail = new RepeatSprite(0, 0, 0, 0);
		holdTail.c = 0xFF0000FF;
		holdTail.c.aF = 0.4;
		holdTail.r = 0;
		eventMarkerBuf = new Buffer<RepeatSprite>(EVENT_MAX_MARKERS, 2, true);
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

	function yToTimeMs(y:Float, receptorY:Float, includeNoteCenter:Bool = true):Float {
		var scrollSpeed = parent.scrollSpeed;
		if (scrollSpeed <= 0)
			scrollSpeed = 1;

		var d = y - receptorY;
		var linear = parent.downScroll ? playheadMs() - d / scrollSpeed : playheadMs() + d / scrollSpeed;

		if (lutCtx == null)
			return linear;

		function centerYAtDiff(q:Int):Float {
			var scale = lutCtx.hasExtendedLUT ? lutCtx.lookupScale(q, lutCtxScale) * lutCtxScale : lutCtxScale;
			var centerOffset = includeNoteCenter ? (lutCtxNoteH * scale) * 0.5 : 0.0;
			return lutCtxNoteY + lutCtx.lookupY(q) + centerOffset;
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
			var em = parent.editorMode;
			if (em.instructionsPopup != null && em.instructionsPopup.opened)
				em.instructionsPopup.drag(x, y);
			else if (em.headerPopup != null && em.headerPopup.opened)
				em.headerPopup.drag(x, y);
			else if (em.eventPopup != null && em.eventPopup.opened)
				em.eventPopup.drag(x, y);
			return;
		}

		var local = toLocal(x, y);
		hoverX = local.x;
		hoverY = local.y;

		if (isDown) {
			if (Math.abs(local.x - downX) > CLICK_SLOP || Math.abs(local.y - downY) > CLICK_SLOP)
				moved = true;
		}

		if (eventPressActive) {
			eventDragCursorY = local.y;
			var edx = local.x - eventPressDownX;
			var edy = local.y - eventPressDownY;
			if (!eventDragging && edx * edx + edy * edy >= CLICK_SLOP * CLICK_SLOP) {
				eventDragging = true;
				haltPlaybackForScroll();
				beginEventDrag();
			}
			if (eventDragging)
				updateEventDragFromCursor(eventDragCursorY);
			return;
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
		if (!hoverEventLane)
			detectHitbox(local.x, local.y);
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

	/** Hit half-size of an event marker diamond. */
	function eventMarkerHitHalf():Float {
		var half = eventObjectSize() * 0.75;
		return half < 10 ? 10 : half;
	}

	/** Index of the event marker whose hitbox is under (x, y), or -1. */
	function eventMarkerAt(x:Float, y:Float):Int {
		var half = eventMarkerHitHalf();
		for (i in 0...eventMarkers.length) {
			var m = eventMarkers[i];
			if (m.y <= -999)
				continue;
			var cx = m.x + m.w * 0.5;
			var cy = m.y + m.h * 0.5;
			if (Math.abs(x - cx) <= half && Math.abs(y - cy) <= half)
				return i;
		}
		return -1;
	}

	function detectEventLane(x:Float, y:Float):Bool {
		hoverEventLane = false;
		hoverEventTimeMs = 0;
		hoverEventMarker = -1;
		hoverEventMarkerTimeMs = 0;

		var noteSystem = parent.noteSystem;
		if (noteSystem == null || noteSystem.strumlines.length == 0) {
			return false;
		}
		var strumline = noteSystem.strumlines[0];
		if (strumline.length == 0 || strumline.receptors[0] == null)
			return false;

		var mi = eventMarkerAt(x, y);
		if (mi >= 0) {
			hoverEventMarker = mi;
			hoverEventMarkerTimeMs = eventMarkerTimes[mi];
			hoverEventTimeMs = snapTime(hoverEventMarkerTimeMs);
			hoverEventLane = true;
			return true;
		}

		var laneW = eventObjectSize() + 8;
		var cx = eventLaneX();
		if (x < cx - laneW * 0.5 || x > cx + laneW * 0.5)
			return false;

		var anchor = strumline.receptors[0].note;
		hoverEventTimeMs = snapTime(yToTimeMs(y, anchor.y, false));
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
					time: Std.parseFloat(Std.string(ev.evTime)),
					id: nextEventId++
				});
			}
		} catch (e:Dynamic) {
			editorEvents = [];
		}
	}

	/** Sorts events by time, then by id so chained events keep their order. **/
	function sortEditorEvents() {
		editorEvents.sort(function(a, b) {
			if (a.time < b.time)
				return -1;
			if (a.time > b.time)
				return 1;
			if (a.id < b.id)
				return -1;
			if (a.id > b.id)
				return 1;
			return 0;
		});
	}

	function saveEvents() {
		sortEditorEvents();
		var out = {events: [for (ev in editorEvents) {evName: ev.name, value1: ev.value1, value2: ev.value2, evTime: ev.time}]};
		try {
			sys.io.File.saveContent('${chartPath}/eventList.json', haxe.Json.stringify(out, "\t"));
		} catch (e:Dynamic) {
		}
	}

	/** Deep copy of the current event list (with ids) for undo / redo. **/
	function captureEventSnapshot():EditorEventSnapshot {
		loadEvents();
		return {
			events: [for (ev in editorEvents) {name: ev.name, value1: ev.value1, value2: ev.value2, time: ev.time, id: ev.id}],
			nextId: nextEventId
		};
	}

	/** Restores an event snapshot, writes eventList.json and rebuilds the markers. **/
	function restoreEventSnapshot(snap:EditorEventSnapshot) {
		if (snap == null)
			return;
		eventsLoaded = true;
		editorEvents = [for (ev in snap.events) {name: ev.name, value1: ev.value1, value2: ev.value2, time: ev.time, id: ev.id}];
		nextEventId = snap.nextId;
		sortEditorEvents();
		saveEvents();
		rebuildEventMarkers();
	}

	function recordEventMutation(before:EditorEventSnapshot, coalesceKey:String = "") {
		var em = parent.editorMode;
		if (em != null && em.edits != null)
			em.edits.pushEventHistory(before, captureEventSnapshot(), coalesceKey);
	}

	function addEventAt(timeMs:Float) {
		var em = parent.editorMode;
		if (em != null && em.eventPopup != null) {
			em.eventPopup.addEventAtTime(timeMs);
			return;
		}
		addEventWith("Camera Zoom", "0.015", "0.003", timeMs);
		syncEventsToConductor();
	}

	/** Event properties formatted without the event name. */
	static function formatEventValue(name:String, value1:String, value2:String):String {
		var n = name != null && name != "" ? name : "Event";
		var v1 = value1 != null ? StringTools.trim(value1) : "";
		var v2 = value2 != null ? StringTools.trim(value2) : "";
		var lower = n.toLowerCase();
		if (BPMChangeArray.isTimeSigEventName(lower) && v1 != "" && v2 != "")
			return '$v1/$v2';
		if ((BPMChangeArray.isBpmEventName(lower) || lower == "change scroll speed") && v1 != "" && v2 != "" && v2 != "0")
			return '$v1 (in $v2 s)';
		if (v1 != "" && v2 != "")
			return '($v1, $v2)';
		if (v1 != "")
			return v1;
		if (v2 != "")
			return v2;
		return "";
	}

	/** Label shown next to an event object: name + its properties. */
	static function formatEventLabel(name:String, value1:String, value2:String):String {
		var n = name != null && name != "" ? name : "Event";
		var value = formatEventValue(name, value1, value2);
		return value != "" ? '$n $value' : n;
	}

	function ensureEventLabel(index:Int):Text {
		while (eventLabels.length <= index && eventLabels.length < EVENT_MAX_LABELS) {
			var label = TextPool.acquire('eventLabel${eventLabels.length}', 0, 0, display, "", "vcr");
			label.scale = 0.5;
			label.outlineColor = 0x000000FF;
			label.outlineSize = 1;
			label.alpha = 0;
			label.addProgram();
			eventLabels.push(label);
		}
		return index < eventLabels.length ? eventLabels[index] : null;
	}

	function hideEventLabels() {
		for (label in eventLabels) {
			if (label != null && label.alpha != 0)
				label.alpha = 0;
		}
	}

	function releaseEventLabels() {
		for (label in eventLabels)
			TextPool.release(label);
		eventLabels = [];
		eventMarkerLabels = [];
	}

	/** Rebuilds the conductor BPM map after an event was added or removed. **/
	function syncEventsToConductor() {
		if (parent == null || parent.disposed)
			return;
		parent.reloadEventSystem();
	}

	function addEventWith(name:String, value1:String, value2:String, timeMs:Float):Int {
		loadEvents();
		var before = captureEventSnapshot();
		var id = nextEventId++;
		editorEvents.push({name: name, value1: value1, value2: value2, time: timeMs, id: id});
		sortEditorEvents();
		saveEvents();
		recordEventMutation(before);
		Main.current.playScrollSound();
		rebuildEventMarkers();
		return id;
	}

	/** Returns the event object with this id, or null. **/
	function getEventById(id:Int):EditorEvent {
		loadEvents();
		for (ev in editorEvents) {
			if (ev.id == id)
				return ev;
		}
		return null;
	}

	/** All events chained on the same event object as `id`, in chain order. **/
	function getEventChain(id:Int):Array<EditorEvent> {
		loadEvents();
		var target:EditorEvent = null;
		for (ev in editorEvents) {
			if (ev.id == id) {
				target = ev;
				break;
			}
		}
		var chain:Array<EditorEvent> = [];
		if (target == null)
			return chain;
		for (ev in editorEvents) {
			if (Math.abs(ev.time - target.time) <= EVENT_CHAIN_TOLERANCE)
				chain.push(ev);
		}
		chain.sort(function(a, b) {
			if (a.id < b.id)
				return -1;
			if (a.id > b.id)
				return 1;
			return 0;
		});
		return chain;
	}

	/** Removes only the event with this id from its chain. **/
	function removeEventById(id:Int):Bool {
		loadEvents();
		for (i in 0...editorEvents.length) {
			if (editorEvents[i].id == id) {
				var before = captureEventSnapshot();
				editorEvents.splice(i, 1);
				saveEvents();
				recordEventMutation(before);
				Main.current.playScrollSound();
				rebuildEventMarkers();
				return true;
			}
		}
		return false;
	}

	/** Updates the stored event object with this id and saves it. Returns true on change. **/
	function updateEventById(id:Int, name:String, value1:String, value2:String, coalesceKey:String = ""):Bool {
		loadEvents();
		for (ev in editorEvents) {
			if (ev.id != id)
				continue;
			if (ev.name == name && ev.value1 == value1 && ev.value2 == value2)
				return false;
			var before = captureEventSnapshot();
			ev.name = name;
			ev.value1 = value1;
			ev.value2 = value2;
			saveEvents();
			recordEventMutation(before, coalesceKey);
			rebuildEventMarkers();
			return true;
		}
		return false;
	}

	/** Drops the cached event list and re-reads eventList.json. **/
	function reloadEvents() {
		eventsLoaded = false;
		editorEvents = [];
		loadEvents();
		rebuildEventMarkers();
	}

	function removeEventNear(timeMs:Float):Bool {
		loadEvents();
		var before = captureEventSnapshot();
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
			recordEventMutation(before);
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
		eventMarkerTimes = [];
		eventMarkerLabels = [];
		eventMarkerIds = [];
		hoverEventLane = false;
		hoverEventTimeMs = 0;
		hoverEventMarker = -1;
		hoverEventMarkerTimeMs = 0;
		hideEventLabels();

		sortEditorEvents();
		var noteSystem = parent.noteSystem;
		if (noteSystem == null || noteSystem.strumlines.length == 0)
			return;
		var strumline = noteSystem.strumlines[0];
		if (strumline.length == 0 || strumline.receptors[0] == null)
			return;
		var span = strumlineSpan();
		if (span == null)
			return;
		var cx = eventLaneX();
		var size = eventObjectSize();

		// Events at the same time are chained into ONE event object.
		var i = 0;
		while (i < editorEvents.length) {
			if (eventMarkers.length >= EVENT_MAX_MARKERS)
				break;
			var ev = editorEvents[i];
			var chainTime = ev.time;
			var labels:Array<String> = [formatEventLabel(ev.name, ev.value1, ev.value2)];
			var j = i + 1;
			while (j < editorEvents.length && Math.abs(editorEvents[j].time - chainTime) <= EVENT_CHAIN_TOLERANCE) {
				var member = editorEvents[j];
				var memberValue = formatEventValue(member.name, member.value1, member.value2);
				if (memberValue != "")
					labels.push(memberValue);
				j++;
			}
			var m = new RepeatSprite(0, 0, size, size);
			m.x = Std.int(cx - size * 0.5);
			m.y = -1000;
			m.c = 0xFFE600FF;
			m.c.aF = 0.6;
			m.r = 45;
			eventMarkers.push(m);
			eventMarkerTimes.push(chainTime);
			// Chained events contribute their values only, without their names.
			eventMarkerLabels.push(labels.join(" + "));
			eventMarkerIds.push(ev.id);
			try
				eventMarkerBuf.addElement(m)
			catch (e) {}
			i = j;
		}
		updateEventMarkers();
	}

	/** Captures the dragged event chain once so crossing other events never merges them. */
	function beginEventDrag() {
		eventDragIds = [];
		eventDragOffsets = [];
		eventDragChanged = false;
		eventDragBefore = null;
		var anchorEv = eventPressId >= 0 ? getEventById(eventPressId) : null;
		if (anchorEv == null)
			return;
		eventDragBefore = captureEventSnapshot();
		var chain = getEventChain(eventPressId);
		for (ev in chain) {
			eventDragIds.push(ev.id);
			eventDragOffsets.push(ev.time - anchorEv.time);
		}
	}

	/** Moves the fixed pressed event chain to the snapped cursor time. */
	function updateEventDragFromCursor(y:Float) {
		if (!eventPressActive || !eventDragging || eventDragIds.length == 0)
			return;
		var noteSystem = parent.noteSystem;
		if (noteSystem == null || noteSystem.strumlines.length == 0)
			return;
		var strumline = noteSystem.strumlines[0];
		if (strumline.length == 0 || strumline.receptors[0] == null)
			return;
		var anchor = strumline.receptors[0].note;
		var luts = noteSystem.movementLUTs;
		if (luts != null && luts.length > 0 && luts[0].length > 0) {
			lutCtx = luts[0][0];
			lutCtxNoteY = anchor.y;
			lutCtxNoteH = anchor.h;
			lutCtxScale = anchor.scale;
		} else {
			lutCtx = null;
		}
		// Markers are drawn at the receptor Y with no half-height offset.
		var timeMs = snapTime(yToTimeMs(y, anchor.y, false));
		if (timeMs < 0)
			timeMs = 0;
		for (i in 0...eventDragIds.length) {
			var ev = getEventById(eventDragIds[i]);
			if (ev == null)
				continue;
			var newTime = timeMs + eventDragOffsets[i];
			if (newTime < 0)
				newTime = 0;
			if (Math.abs(ev.time - newTime) > 0.000001)
				eventDragChanged = true;
			ev.time = newTime;
		}
		if (eventPressMarker >= 0 && eventPressMarker < eventMarkerTimes.length)
			eventMarkerTimes[eventPressMarker] = timeMs;
		hoverEventMarkerTimeMs = timeMs;
		updateEventMarkers();
	}

	/** Aborts an event press or drag and restores the event times before the drag. */
	function cancelEventDrag() {
		if (!eventPressActive && !eventDragging)
			return;
		var before = eventDragBefore;
		eventPressActive = false;
		eventDragging = false;
		eventPressMarker = -1;
		eventPressId = -1;
		eventDragBefore = null;
		eventDragIds = [];
		eventDragOffsets = [];
		eventDragChanged = false;
		if (before != null) {
			restoreEventSnapshot(before);
			syncEventsToConductor();
		} else {
			rebuildEventMarkers();
		}
	}

	/** Saves the dragged event chain time and records one undo entry. */
	function finishEventDrag() {
		var before = eventDragBefore;
		var changed = eventDragChanged;
		eventDragBefore = null;
		eventDragIds = [];
		eventDragOffsets = [];
		eventDragChanged = false;
		if (!changed || before == null) {
			rebuildEventMarkers();
			return;
		}
		var afterPreview = captureEventSnapshot();
		var em = parent.editorMode;
		if (em != null && em.edits != null && EditorEditSystem.eventSnapshotsEqual(before, afterPreview)) {
			rebuildEventMarkers();
			return;
		}
		saveEvents();
		rebuildEventMarkers();
		syncEventsToConductor();
		if (em != null && em.edits != null)
			em.edits.pushEventHistory(before, captureEventSnapshot());
		Main.current.playScrollSound();
	}

	/** Moves the event objects to their time positions every frame (same curve as notes). */
	function updateEventMarkers() {
		if (eventMarkerBuf == null || eventMarkers.length == 0) {
			hideEventLabels();
			return;
		}
		var noteSystem = parent.noteSystem;
		if (noteSystem == null || noteSystem.strumlines.length == 0) {
			hideEventLabels();
			return;
		}
		var strumline = noteSystem.strumlines[0];
		if (strumline == null || strumline.length == 0 || strumline.receptors[0] == null) {
			hideEventLabels();
			return;
		}
		var anchor = strumline.receptors[0].note;
		var lut = (noteSystem.movementLUTs != null && noteSystem.movementLUTs.length > 0 && noteSystem.movementLUTs[0].length > 0) ? noteSystem.movementLUTs[0][0] : null;
		var renderPos = playheadMs();
		var scrollSpeed = scrollSpeedClamped();
		var size = eventObjectSize();
		var cx = eventLaneX();
		var span = strumlineSpan();
		if (span == null) {
			hideEventLabels();
			return;
		}

		var labelUsed = 0;
		for (i in 0...eventMarkers.length) {
			var m = eventMarkers[i];
			var timeMs = eventMarkerTimes[i];
			var d = -(timeMs - renderPos) * scrollSpeed;
			if (parent.downScroll)
				d = -d;
			var y = anchor.y + (lut != null ? lut.lookupY(Std.int(d)) : Std.int(d));
			if (y < -100 || y > Main.INITIAL_HEIGHT + 100) {
				m.y = -1000;
				continue;
			}
			m.w = size;
			m.h = size;
			m.x = Std.int(cx - size * 0.5);
			m.y = Std.int(y - size * 0.5);

			if (labelUsed < EVENT_MAX_LABELS) {
				var label = ensureEventLabel(labelUsed);
				if (label != null) {
					var labelStr = i < eventMarkerLabels.length ? eventMarkerLabels[i] : "";
					if (label.text != labelStr)
						label.text = labelStr;
					var lx = m.x - label.width - 8;
					if (lx < 2)
						lx = m.x + size + 8;
					label.x = lx;
					label.y = m.y + (size - label.height) * 0.5;
					if (label.alpha != 1)
						label.alpha = 1;
					labelUsed++;
				}
			}
		}
		for (i in labelUsed...eventLabels.length) {
			var label = eventLabels[i];
			if (label != null && label.alpha != 0)
				label.alpha = 0;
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
		if (em != null && em.headerPopup != null && em.headerPopup.opened) {
			if (button == MouseButton.LEFT)
				em.headerPopup.click(x, y);
			tripleClicks = 0;
			return;
		}
		if (em != null && em.eventPopup != null && em.eventPopup.opened) {
			if (button == MouseButton.LEFT)
				em.eventPopup.click(x, y);
			tripleClicks = 0;
			return;
		}

		var local = toLocal(x, y);

		if (detectEventLane(local.x, local.y)) {
			if (button == MouseButton.LEFT) {
				if (hoverEventMarker >= 0) {
					var evId = hoverEventMarker < eventMarkerIds.length ? eventMarkerIds[hoverEventMarker] : -1;
					eventPressActive = true;
					eventDragging = false;
					eventPressMarker = hoverEventMarker;
					eventPressId = evId;
					eventPressDownX = local.x;
					eventPressDownY = local.y;
					eventDragCursorY = local.y;
					eventDragIds = [];
					eventDragOffsets = [];
					eventDragBefore = null;
					eventDragChanged = false;
				} else {
					addEventAt(hoverEventTimeMs);
				}
			} else if (button == MouseButton.RIGHT) {
				var removed = hoverEventMarker >= 0 ? removeEventNear(hoverEventMarkerTimeMs) : removeEventNear(hoverEventTimeMs);
				if (removed)
					syncEventsToConductor();
			}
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
			if (!marqueeAdditive)
				em.edits.clearSelection();
			haltPlaybackForScroll();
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
			var em = parent.editorMode;
			if (em.instructionsPopup != null && em.instructionsPopup.opened)
				em.instructionsPopup.release(x, y);
			else if (em.headerPopup != null && em.headerPopup.opened)
				em.headerPopup.release(x, y);
			else if (em.eventPopup != null && em.eventPopup.opened)
				em.eventPopup.release(x, y);
			return;
		}

		if (button == MouseButton.LEFT) {
			if (eventPressActive) {
				var wasDragging = eventDragging;
				var evId = eventPressId;
				eventPressActive = false;
				eventDragging = false;
				eventPressMarker = -1;
				eventPressId = -1;
				if (wasDragging) {
					finishEventDrag();
				} else {
					var em = parent.editorMode;
					if (em != null && em.eventPopup != null) {
						if (evId >= 0)
							em.eventPopup.openForEvent(evId);
						else
							em.eventPopup.open();
					}
				}
				var localE = toLocal(x, y);
				detectEventLane(localE.x, localE.y);
				updateSquareVisual();
				return;
			}
			if (!isDown)
				return;
			isDown = false;

			if (marqueeing) {
				marqueeing = false;
				if (parent.editorMode != null && parent.editorMode.edits != null) {
					if (!moved)
						parent.editorMode.edits.clearSelection();
					parent.editorMode.updateReadout();
				}
				var localM = toLocal(x, y);
				detectHitbox(localM.x, localM.y);
				updateSquareVisual();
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
				acted = removeEventNear(hoverEventMarker >= 0 ? hoverEventMarkerTimeMs : hoverEventTimeMs);
				if (acted)
					syncEventsToConductor();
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
		if (parent.editorMode != null && parent.editorMode.anyPopupOpen()) {
			var em = parent.editorMode;
			if (em.headerPopup != null && em.headerPopup.opened)
				em.headerPopup.wheel(deltaY);
			else if (em.eventPopup != null && em.eventPopup.opened)
				em.eventPopup.wheel(deltaY);
			return;
		}

		haltPlaybackForScroll();

		var notches = -Math.floor(deltaY);
		if (notches == 0)
			return;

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
		var showHeld = isDown && downOnGrid && downLane >= 0;
		var lane = showHeld ? downLane : hoverLane;
		var strumlineIdx = showHeld ? downStrumline : hoverStrumline;
		var timeMs = showHeld ? downTimeMs : hoverTimeMs;

		if (lane < 0 || strumlineIdx < 0) {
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

		if (squareBuf != null) {
			try {
				squareBuf.updateElement(square);
				squareBuf.updateElement(holdTail);
				squareBuf.update();
			} catch (e) {}
		}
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

		var stepCrochet = conductor.stepCrochet;
		var measureCrochet = conductor.measureCrochet;
		var mapVersion = conductor.bpmChanges != null ? conductor.bpmChanges.version : 0;
		if (gridActive && renderPos == gridLastPos && scrollSpeed == gridLastSpeed && alpha == gridLastAlpha
			&& stepCrochet == gridLastStep && measureCrochet == gridLastMeasure && mapVersion == gridLastVersion)
			return;
		gridLastPos = renderPos;
		gridLastSpeed = scrollSpeed;
		gridLastAlpha = alpha;
		gridLastStep = stepCrochet;
		gridLastMeasure = measureCrochet;
		gridLastVersion = mapVersion;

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

		if (eventPressActive && eventDragging)
			updateEventDragFromCursor(eventDragCursorY);

		if (!eventsLoaded)
			rebuildEventMarkers();
		else
			updateEventMarkers();

		updateGridVisual();

		updateSelectionVisual();

		if (holdEditing) {
			updateSquareVisual();
			return;
		}
		if (hoverLane >= 0 || hoverEventLane || (isDown && downOnGrid))
			detectHitbox(hoverX, hoverY);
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
		square.w = 0;
		square.h = 0;
		holdTail.w = 0;
		holdTail.h = 0;
		selectionBox.hideBox();
		selectionBounds.hideBox();
		squareBuf.addElement(square);
		squareBuf.addElement(holdTail);
		selectionBox.addToBuffer(selBuf);
		selectionBounds.addToBuffer(selBuf);
		try {
			squareBuf.updateElement(square);
			squareBuf.updateElement(holdTail);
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
		try {
			squareBuf.removeElement(square);
			squareBuf.removeElement(holdTail);
			selectionBox.removeFromBuffer(selBuf);
			selectionBounds.removeFromBuffer(selBuf);
		} catch (e) {}
		for (m in eventMarkers) {
			try
				eventMarkerBuf.removeElement(m)
			catch (e) {}
		}
		eventMarkers = [];
		eventPressActive = false;
		eventDragging = false;
		eventPressMarker = -1;
		eventPressId = -1;
		eventDragIds = [];
		eventDragOffsets = [];
		eventDragBefore = null;
		eventDragChanged = false;
		releaseEventLabels();
		if (squareProg.isIn(display))
			display.removeProgram(squareProg);
		if (eventMarkerProg.isIn(display))
			display.removeProgram(eventMarkerProg);
		if (selProg.isIn(display))
			display.removeProgram(selProg);
		if (gridProg.isIn(display))
			display.removeProgram(gridProg);
	}

	function dispose() {
		detach();
		square = null;
		holdTail = null;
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
		gridProg = null;
		selProg = null;
	}
}
