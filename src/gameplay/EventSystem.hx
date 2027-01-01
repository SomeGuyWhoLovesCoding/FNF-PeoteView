package gameplay;

import haxe.Json;
import sys.io.File;
import haxe.ds.ArraySort;
import underlying.rhythm.BPMChangeArray;

using StringTools;

/**
	A mimimal event system for Funkin' View, only using struct objects.
	@since 0.94
**/
@:publicFields
class EventSystem {
	var parsedObjects(default, null):Array<EventObject>;
	var parent(default, null):PlayField;

	var nextEventTime:Float = Math.POSITIVE_INFINITY;
	var lastTriggeredIndex:Int = -1;

	var eventTimers(default, null):Array<EventTimer>;

	// --- Conductor events (BPM / time signature changes) ---
	var conductorEventIndex:Int = 0;
	var lastConductorTime:Float = -1e12;
	var hasConductorState:Bool = false;

	function new(parent:PlayField) {
		this.parent = parent;
		parsedObjects = [];
		eventTimers = [];
		parent.scanForEventFile(this);
	}

	function init() {
		ArraySort.sort(parsedObjects, function(a, b) {
			if (a.evTime < b.evTime)
				return -1;
			if (a.evTime > b.evTime)
				return 1;
			return 0;
		});

		if (parsedObjects.length > 0) {
			nextEventTime = parsedObjects[0].evTime;
		}
	}

	/**
	 * Binary search to find the index of the first event strictly greater than currentTime.
	 * All events before this index are <= currentTime and should be triggered.
	 */
	inline function binarySearchNext(currentTime:Float):Int {
		var low = 0;
		var high = parsedObjects.length;

		while (low < high) {
			var mid = (low + high) >>> 1;
			if (parsedObjects[mid].evTime <= currentTime) {
				low = mid + 1;
			} else {
				high = mid;
			}
		}
		return low;
	}

	function update(deltaTime:Float, songTime:Float) {
		syncConductor(songTime);
		// The editor only needs the conductor (BPM / time signature) events:
		// visual events would fight with editing and are skipped there.
		if (parent.playfieldEditorMode)
			return;
		if (songTime >= nextEventTime) {
			var cutoffIndex = binarySearchNext(songTime);

			for (i in (lastTriggeredIndex + 1)...cutoffIndex) {
				var ev = parsedObjects[i];
				triggerEvent(ev);
			}

			lastTriggeredIndex = cutoffIndex - 1;

			if (cutoffIndex < parsedObjects.length) {
				nextEventTime = parsedObjects[cutoffIndex].evTime;
			} else {
				nextEventTime = Math.POSITIVE_INFINITY; // No more events left in the song
			}
		}

		for (timer in eventTimers) {
			if (songTime < timer.startTime || songTime > timer.endTime)
				continue;
			processEventTimer(timer);
		}

		updateScrollTween(deltaTime);
	}

	// Change Scroll Speed value 2 is a transition time in seconds.
	var scrollTweenActive:Bool = false;
	var scrollTweenElapsedMs:Float = 0;
	var scrollTweenDurationMs:Float = 0;
	var scrollTweenFrom:Float = 1;
	var scrollTweenTo:Float = 1;

	function updateScrollTween(deltaTime:Float) {
		if (!scrollTweenActive)
			return;
		scrollTweenElapsedMs += deltaTime;
		var t = scrollTweenDurationMs > 0 ? scrollTweenElapsedMs / scrollTweenDurationMs : 1;
		if (t >= 1) {
			t = 1;
			scrollTweenActive = false;
		}
		parent.scrollSpeed = scrollTweenFrom + (scrollTweenTo - scrollTweenFrom) * t;
	}

	/**
	 * If the song time jumps (e.g. seeking in editor, or a massive resync), 
	 * use binary search to instantly reset the state without a linear scan.
	 */
	function seek(time:Float) {
		lastTriggeredIndex = binarySearchNext(time) - 1;

		if (lastTriggeredIndex + 1 < parsedObjects.length) {
			nextEventTime = parsedObjects[lastTriggeredIndex + 1].evTime;
		} else {
			nextEventTime = Math.POSITIVE_INFINITY;
		}
		resetConductorAt(time);
	}

	// ===================================================================
	// Conductor events (BPM / time signature)
	// ===================================================================

	/**
		Rebuilds the complete BPM / time signature map of the song on the
		conductor from the header base and EVERY parsed event.
		The map is timeline-based, so adding or removing an event simply
		rebuilds it and the conductor syncs at once.
	**/
	function resetConductorAt(songTimeMs:Float) {
		var conductor = Main.conductor;
		if (conductor != null && Chart.header != null) {
			var header = Chart.header;
			var ts = header.timeSig != null && header.timeSig.length > 1 ? header.timeSig : [4, 4];
			conductor.resetToBase(header.bpm, ts[0], ts[1]);
			for (ev in parsedObjects)
				applyConductorEvent(ev);
		}
		conductorEventIndex = parsedObjects.length;
		lastConductorTime = songTimeMs;
		hasConductorState = true;
	}

	function syncConductor(songTimeMs:Float) {
		if (!hasConductorState) {
			resetConductorAt(songTimeMs);
			return;
		}
		lastConductorTime = songTimeMs;
	}

	function applyConductorEvent(ev:EventObject) {
		var conductor = Main.conductor;
		if (conductor == null)
			return;
		var name = ev.evName != null ? ev.evName.trim().toLowerCase() : "";
		if (BPMChangeArray.isBpmEventName(name)) {
			var bpmVal = BPMChangeArray.parseFirstFloat(ev.value1);
			if (bpmVal != null && bpmVal > 0) {
				// Value 2 = time in seconds until the new BPM starts (empty or 0 = at once).
				var transition = BPMChangeArray.parseFirstFloat(ev.value2);
				var delay = transition != null && transition > 0 ? transition * 1000.0 : 0;
				conductor.bpmChangeAt(ev.evTime + delay, bpmVal);
			}
		} else if (BPMChangeArray.isTimeSigEventName(name)) {
			var sig = BPMChangeArray.parseTimeSig(ev.value1, ev.value2);
			if (sig != null)
				conductor.timeSigChangeAt(ev.evTime, sig[0], sig[1]);
		}
	}

	var persistentShake:Vec2;

	function triggerEvent(ev:EventObject) {
		var v1 = ev.value1 != null ? ev.value1 : "";
		var v2 = ev.value2 != null ? ev.value2 : "";
		var props = (v1 == "" && v2 == "") ? "no properties" : 'value1="$v1", value2="$v2"';
		Sys.println('[ Event System ] ${ev.evName} triggered ($props)');
		var value1 = Std.parseFloat(ev.value1.trim());
		var value2 = Std.parseFloat(ev.value2.trim());

		#if linc_luajit_funkinview
		if (parent.funkinviewlua != null)
			parent.funkinviewlua.callFunction('preTriggerEvent', ev.evName, ev.value1, ev.value2);
		#end

		if (parent.display == null)
			return;
		var display = parent.display;
		if (parent.view == null)
			return;
		var view = parent.view;

		switch (ev.evName) {
			case "Camera Zoom" | "Add Camera Zoom":
				view.fov += Math.isNaN(value1) ? 0.015 : value1;
				display.fov += Math.isNaN(value2) ? 0.003 : value2;

			case 'Change Scroll Speed':
				if (Math.isNaN(value1))
					value1 = 1;
				var transition = Std.parseFloat(ev.value2.trim());
				if (Math.isNaN(transition) || transition <= 0) {
					scrollTweenActive = false;
					parent.scrollSpeed = value1;
				} else {
					scrollTweenFrom = parent.scrollSpeed;
					scrollTweenTo = value1;
					scrollTweenElapsedMs = 0;
					scrollTweenDurationMs = transition * 1000.0;
					scrollTweenActive = true;
				}

			case "Screen Shake":
				// if (Math.isNaN(value1)) value1 = 0;
				// if (Math.isNaN(value2)) value2 = 0;

				var time = Std.parseFloat(ev.value2.split(',')[0]);
				if (Math.isNaN(time))
					time = 0;

				eventTimers.push(new EventTimer(ev.evTime, ev.evTime + (time * 1000.0), ev, (ev) -> {
					Sys.println('  [ Event System ] Screen shake is done! It lasted about ${Math.round(value2 / 1000)} seconds.');
				}));
		}

		#if linc_luajit_funkinview
		if (parent.funkinviewlua == null)
			return;
		parent.funkinviewlua.callFunction('triggerEvent', ev.evName, ev.value1, ev.value2);
		#end
	}

	// For Screen Shake event
	var additiveDispShake:Point = {x: 0, y: 0, isSmooth: true};
	var additiveViewShake:Point = {x: 0, y: 0, isSmooth: true};

	function processEventTimer(eventTimer:EventTimer) {
		var ev = eventTimer.eventObject;
		var value1 = ev.value1;
		var value2 = ev.value2;
		// trace("Event timer screen shake?");

		switch (ev.evName) {
			case "Screen Shake":
				if (parent.display == null)
					return;
				var display = parent.display;
				if (parent.view == null)
					return;
				var view = parent.view;

				//BOTTLENECK: mid [per-frame String.split + parse of shake params every frame while shake EventTimer is active] | FIX: [pre-parse split values once at EventTimer creation and cache floats]
				var v1split = value1.split(',');
				var v2split = value2.split(',');
				var dispSplit:Float = Std.parseFloat(v1split[1].trim());
				var viewSplit:Float = Std.parseFloat(v2split[1].trim());
				if (Math.isNaN(dispSplit))
					dispSplit = 0;
				if (Math.isNaN(viewSplit))
					viewSplit = 0;

				var xAxesDisp = v1split.length == 4 ? v1split[2] != null ? -1 : 0 : -1;
				var yAxesDisp = v1split.length == 4 ? v1split[3] != null ? -1 : 0 : -1;
				var xAxesView = v2split.length == 4 ? v2split[2] != null ? -1 : 0 : -1;
				var yAxesView = v2split.length == 4 ? v2split[3] != null ? -1 : 0 : -1;

				// &ing 0 turns every value you and into zero and I think that's sick
				var axesXDisp = (dispSplit / 16) * (display.width & xAxesDisp);
				var axesYDisp = (dispSplit / 16) * (display.height & yAxesDisp);
				var axesXView = (viewSplit / 16) * (view.width & xAxesView);
				var axesYView = (viewSplit / 16) * (view.height & yAxesView);

				parent.additiveDispShake.x += axesXDisp;
				parent.additiveDispShake.y += axesYDisp;
				parent.additiveViewShake.x += axesXView;
				parent.additiveViewShake.y += axesYView;
		}
	}

	function clearEventTimers() {
		while (eventTimers.pop() != null) {}
	}
}

/**
	Small event object made into a struct.
**/
#if cpp
@:unreflective
#end
@:struct
@:publicFields
class EventObject {
	var evName:String;
	var value1:Value1;
	var value2:Value2;
	var evTime:Double;

	function new(v1:String, v2:Value1, v3:Value2, v4:Double) {
		evName = v1;
		value1 = v2;
		value2 = v3;
		evTime = v4;
	}
}

@:publicFields
typedef RawEventObject = {
	var evName:String;
	var value1:Value1;
	@:optional
	var value2:Value2;
	var evTime:Double;
}

typedef Value1 = String;
typedef Value2 = String;
typedef Double = #if cpp cpp.Float64 #else Float #end;
