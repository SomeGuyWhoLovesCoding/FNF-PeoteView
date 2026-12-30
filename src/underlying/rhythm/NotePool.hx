package underlying.rhythm;

import tooling.Stack;
import underlying.rhythm.NoteVB.VirtualNote;
import underlying.rhythm.NoteVB.VirtualSustain;

@:publicFields
class NotePool {
	var inactiveVirtualNotes(default, null):Stack<VirtualNote>;
	var inactiveVirtualSusses(default, null):Stack<VirtualSustain>;

	// Sparse slots keyed by the note's unique Int64 id. Spam markers can have
	// billions of notes (and ids above 2^31), so a dense id-indexed array is
	// never used. Only notes that actually got a pool slot exist as entries,
	// and recycled ids are released through recycleWindowRange.
	var virtualNoteSlots:Map<Int64, VirtualNote>;
	var virtualSustainSlots:Map<Int64, VirtualSustain>;
	var virtualNoteIds:Array<Int64>;
	var virtualSustainIds:Array<Int64>;
	var poolEpoch:Int = 0;

	var noteStore(default, null):Array<Note>;
	var sustainStore(default, null):Array<Sustain>;

	var noteSlot:Int = 0;
	var sustainSlot:Int = 0;
	var prevNoteCount:Int = 0;
	var prevSustainCount:Int = 0;
	var virtualNoteCount:Int = 0;
	var virtualSustainCount:Int = 0;

	static var GC_TRIM:Int = 2048;
	static inline var MAX_WINDOW_RESERVE:Int = 4000000;

	var frameOpen:Bool = false;

	var noteGeneration:Int = 0;

	var parent(default, null):NoteSystem;

	var recycleKeyScratch:Array<Int64> = [];

	function new(parent:NoteSystem) {
		this.parent = parent;
		inactiveVirtualNotes = new Stack<VirtualNote>();
		inactiveVirtualSusses = new Stack<VirtualSustain>();
		virtualNoteSlots = new Map<Int64, VirtualNote>();
		virtualSustainSlots = new Map<Int64, VirtualSustain>();
		virtualNoteIds = [];
		virtualSustainIds = [];
		noteStore = [];
		sustainStore = [];
	}

	function getNote(id:Int, cmd:MetaNoteCmd, index:Int64):VirtualNote {
		var obj = virtualNoteSlots.get(index);
		if (obj == null) {
			obj = inactiveVirtualNotes.pop();
			if (obj == null) {
				obj = new VirtualNote(0, 0, 0);
			}
			obj.onFreeStack = false;
			virtualNoteSlots.set(index, obj);
			virtualNoteIds.push(index);
			virtualNoteCount++;
		}
		obj.poolStamp = poolEpoch;

		obj.initialAlpha = Note.defaultAlpha;
		obj.addedAlpha = 0;
		obj.notesInOne = 1;
		if (obj.ref == null)
			obj.ref = new MetaNote(cmd.position, cmd.duration, cmd.index, cmd.type, cmd.lane);
		obj.ref.setFields(cmd.position, cmd.duration, cmd.kind);
		obj.renderPos = cmd.renderPosition;
		return obj;
	}

	inline function peekNote(index:Int64):MetaNote {
		var obj = virtualNoteSlots.get(index);
		return obj == null ? null : obj.ref;
	}

	function getSustain(id:Int, n:MetaNote, index:Int64):VirtualSustain {
		var obj = virtualSustainSlots.get(index);
		if (obj == null) {
			obj = inactiveVirtualSusses.pop();
			if (obj == null)
				obj = new VirtualSustain(-9999, -9999, 0, 0);
			obj.onFreeStack = false;
			virtualSustainSlots.set(index, obj);
			virtualSustainIds.push(index);
			virtualSustainCount++;
		}
		obj.poolStamp = poolEpoch;

		obj.alpha = Sustain.defaultAlpha;
		obj.ref = null;
		obj.w = 0;
		obj.length = 0;
		obj.speed = parent.parent.scrollSpeed;
		obj.scale = 1;
		obj.r = 0;
		return obj;
	}

	function putNote(cmd:MetaNoteCmd, index:Int64) {
		var obj = virtualNoteSlots.get(index);
		if (obj != null && (obj.ref == null || !MetaNote.sameFields(obj.ref,
			cmd.position, cmd.duration, cmd.index, cmd.type, cmd.lane))) {
			if (parent.noteSpawner != null)
				parent.noteSpawner.recycleWindowForEdit();
			else
				recycleNoteAt(index);
			return;
		}
		recycleNoteAt(index);
	}

	function recycleNoteAt(index:Int64) {
		var obj = virtualNoteSlots.get(index);
		if (obj != null) {
			if (!obj.onFreeStack) {
				obj.onFreeStack = true;
				inactiveVirtualNotes.push(obj);
			}
			virtualNoteSlots.remove(index);
			virtualNoteCount--;
		}
	}

	function putSustain(cmd:MetaNoteCmd, index:Int64) {
		var obj = virtualSustainSlots.get(index);
		if (obj != null && (obj.ref == null || obj.ref.ref == null
			|| !MetaNote.sameFields(obj.ref.ref, cmd.position, cmd.duration,
				cmd.index, cmd.type, cmd.lane))) {
			if (parent.noteSpawner != null)
				parent.noteSpawner.recycleWindowForEdit();
			else
				recycleSustainAt(index);
			return;
		}
		recycleSustainAt(index);
	}

	function recycleSustainAt(index:Int64) {
		var obj = virtualSustainSlots.get(index);
		if (obj != null) {
			obj.ref = null;
			if (!obj.onFreeStack) {
				obj.onFreeStack = true;
				inactiveVirtualSusses.push(obj);
			}
			virtualSustainSlots.remove(index);
			virtualSustainCount--;
		}
	}

	function recycleWindowRange(lo:Int64, hi:Int64) {
		if (lo >= hi)
			return;
		if (virtualNoteCount == 0 && virtualSustainCount == 0)
			return;
		recycleNoteRange(lo, hi);
		recycleSustainRange(lo, hi);
	}

	function recycleNoteRange(lo:Int64, hi:Int64) {
		var ids = virtualNoteIds;
		var n = ids.length;
		var w = 0;
		var i = 0;
		while (i < n) {
			var k = ids[i++];
			if (k >= lo && k < hi)
				recycleNoteAt(k);
			else
				ids[w++] = k;
		}
		if (w != n)
			ids.resize(w);
	}

	function recycleSustainRange(lo:Int64, hi:Int64) {
		var ids = virtualSustainIds;
		var n = ids.length;
		var w = 0;
		var i = 0;
		while (i < n) {
			var k = ids[i++];
			if (k >= lo && k < hi)
				recycleSustainAt(k);
			else
				ids[w++] = k;
		}
		if (w != n)
			ids.resize(w);
	}

	function beginNoteWindow() {
		poolEpoch++;
	}

	function endNoteWindow() {
		var ids = virtualNoteIds;
		var n = ids.length;
		var w = 0;
		var i = 0;
		while (i < n) {
			var k = ids[i++];
			var obj = virtualNoteSlots.get(k);
			if (obj == null)
				continue;
			if (obj.poolStamp != poolEpoch)
				recycleNoteAt(k);
			else
				ids[w++] = k;
		}
		if (w != n)
			ids.resize(w);

		var sids = virtualSustainIds;
		n = sids.length;
		w = 0;
		i = 0;
		while (i < n) {
			var k = sids[i++];
			var obj = virtualSustainSlots.get(k);
			if (obj == null)
				continue;
			if (obj.poolStamp != poolEpoch)
				recycleSustainAt(k);
			else
				sids[w++] = k;
		}
		if (w != n)
			sids.resize(w);
	}

	inline function liveVirtualCount():Int {
		return virtualNoteCount + virtualSustainCount;
	}

	inline function beginFrame() {
		noteSlot = 0;
		sustainSlot = 0;
		frameOpen = true;
	}

	function acquireNote():Note {
		var slot = noteSlot++;
		if (slot < noteStore.length)
			return noteStore[slot];
		var note = new Note(0, 0, 0, 0, NoteSystem.typeToHandle[0]);
		note.x = -9999;
		note.y = -9999;
		note.initialAlpha = 0;
		note.addedAlpha = 0;
		NoteSystem.notesBuf.addElement(note);
		noteStore.push(note);
		return note;
	}

	function acquireSustain():Sustain {
		var slot = sustainSlot++;
		if (slot < sustainStore.length)
			return sustainStore[slot];
		var sustain = new Sustain(-9999, -9999, 0, 0, NoteSystem.typeToHandle[0], 0, 1, 1, 0);
		sustain.x = -9999;
		sustain.y = -9999;
		NoteSystem.sustainsBuf.addElement(sustain);
		sustainStore.push(sustain);
		return sustain;
	}

	function endFrame() {
		if (!frameOpen)
			return;
		frameOpen = false;

		var keepVirtual = liveVirtualCount() + 1024;
		var virtualRemoved = 0;
		while (inactiveVirtualNotes.length > keepVirtual) {
			inactiveVirtualNotes.pop();
			++virtualRemoved;
		}
		while (inactiveVirtualSusses.length > keepVirtual) {
			inactiveVirtualSusses.pop();
			++virtualRemoved;
		}
		if (virtualRemoved >= GC_TRIM) {
			var keptNotes = inactiveVirtualNotes;
			inactiveVirtualNotes = new Stack<VirtualNote>();
			for (n in keptNotes)
				inactiveVirtualNotes.push(n);
			var keptSusses = inactiveVirtualSusses;
			inactiveVirtualSusses = new Stack<VirtualSustain>();
			for (s in keptSusses)
				inactiveVirtualSusses.push(s);
		}

		var n = noteStore.length;
		var parkEnd = prevNoteCount < n ? prevNoteCount : n;
		var i = noteSlot;
		while (i < parkEnd) {
			var note = noteStore[i];
			if (note.x != -9999) {
				note.x = -9999;
				note.y = -9999;
				note.initialAlpha = 0;
				note.addedAlpha = 0;
			}
			i++;
		}
		prevNoteCount = noteSlot;

		var m = sustainStore.length;
		var parkSusEnd = prevSustainCount < m ? prevSustainCount : m;
		var j = sustainSlot;
		while (j < parkSusEnd) {
			var sustain = sustainStore[j];
			if (sustain.x != -9999) {
				sustain.x = -9999;
				sustain.y = -9999;
				sustain.w = 0;
			}
			j++;
		}
		prevSustainCount = sustainSlot;
	}

	function dispose() {
		noteStore = null;
		sustainStore = null;
		inactiveVirtualNotes = null;
		inactiveVirtualSusses = null;
		virtualNoteSlots = null;
		virtualSustainSlots = null;
		virtualNoteIds = null;
		virtualSustainIds = null;
		recycleKeyScratch = null;
		frameOpen = false;
	}

	static function reserveNoteGrowth(buf:Buffer<Note>, wanted:Int) {
		if (buf == null || wanted <= 0)
			return;
		var used:Int = @:privateAccess buf._maxElements;
		var capacity:Int = @:privateAccess buf._elements.length;
		var free = capacity - used;
		if (free >= wanted)
			return;
		@:privateAccess buf._growSize = wanted - free;
	}

	static function reserveSustainGrowth(buf:Buffer<Sustain>, wanted:Int) {
		if (buf == null || wanted <= 0)
			return;
		var used:Int = @:privateAccess buf._maxElements;
		var capacity:Int = @:privateAccess buf._elements.length;
		var free = capacity - used;
		if (free >= wanted)
			return;
		@:privateAccess buf._growSize = wanted - free;
	}

	var pendingNoteGrow:Int = 0;
	var pendingSustainGrow:Int = 0;

	function reserveWindow(bottom:Int64, top:Int64) {
		if (top <= bottom)
			return;
		var diff = Int64.sub(top, bottom);
		var count = MAX_WINDOW_RESERVE;
		if (diff < Int64.ofInt(MAX_WINDOW_RESERVE))
			count = Int64.toInt(diff);
		if (count <= 0)
			return;
		var noteTarget = count > noteStore.length * 3 + 1024 ? noteStore.length * 3 + 1024 : count;
		var susTarget = count > sustainStore.length * 3 + 1024 ? sustainStore.length * 3 + 1024 : count;
		reserveNoteGrowth(NoteSystem.notesBuf, noteTarget);
		reserveSustainGrowth(NoteSystem.sustainsBuf, susTarget);
		if (noteTarget > pendingNoteGrow)
			pendingNoteGrow = noteTarget;
		if (susTarget > pendingSustainGrow)
			pendingSustainGrow = susTarget;
	}

	function applyPendingGrowth() {
		if (pendingNoteGrow > 0) {
			growNoteBuffer(NoteSystem.notesBuf, pendingNoteGrow);
			pendingNoteGrow = 0;
		}
		if (pendingSustainGrow > 0) {
			growSustainBuffer(NoteSystem.sustainsBuf, pendingSustainGrow);
			pendingSustainGrow = 0;
		}
	}

	static function growNoteBuffer(buf:Buffer<Note>, wanted:Int) {
		if (buf == null || wanted <= 0)
			return;
		var used:Int = @:privateAccess buf._maxElements;
		var capacity:Int = @:privateAccess buf._elements.length;
		if (capacity - used >= wanted)
			return;
		@:privateAccess buf.changeBufferSize(used + wanted);
	}

	static function growSustainBuffer(buf:Buffer<Sustain>, wanted:Int) {
		if (buf == null || wanted <= 0)
			return;
		var used:Int = @:privateAccess buf._maxElements;
		var capacity:Int = @:privateAccess buf._elements.length;
		if (capacity - used >= wanted)
			return;
		@:privateAccess buf.changeBufferSize(used + wanted);
	}

	function reset() {
		prevNoteCount = noteStore.length;
		prevSustainCount = sustainStore.length;
		noteSlot = 0;
		sustainSlot = 0;
		frameOpen = false;
		noteGeneration++;

		inactiveVirtualNotes = new Stack<VirtualNote>();
		for (obj in virtualNoteSlots) {
			obj.onFreeStack = false;
			inactiveVirtualNotes.push(obj);
		}
		virtualNoteSlots.clear();
		virtualNoteCount = 0;

		inactiveVirtualSusses = new Stack<VirtualSustain>();
		for (obj in virtualSustainSlots) {
			obj.onFreeStack = false;
			obj.ref = null;
			inactiveVirtualSusses.push(obj);
		}
		virtualSustainSlots.clear();
		virtualSustainCount = 0;
		virtualNoteIds.resize(0);
		virtualSustainIds.resize(0);
		recycleKeyScratch.resize(0);
	}
}
