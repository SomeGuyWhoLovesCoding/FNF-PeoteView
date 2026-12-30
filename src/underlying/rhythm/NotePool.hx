package underlying.rhythm;

import tooling.Stack;
import underlying.rhythm.NoteVB.VirtualNote;
import underlying.rhythm.NoteVB.VirtualSustain;

@:publicFields
class NotePool {
	var inactiveVirtualNotes(default, null):Stack<VirtualNote>;
	var inactiveVirtualSusses(default, null):Stack<VirtualSustain>;

	var virtualNoteSlots:Array<VirtualNote>;
	var virtualSustainSlots:Array<VirtualSustain>;

	var slotBase:Int = 0;


	var noteStore(default, null):Array<Note>;
	var sustainStore(default, null):Array<Sustain>;

	var noteSlot:Int = 0;
	var sustainSlot:Int = 0;
	var prevNoteCount:Int = 0;
	var prevSustainCount:Int = 0;

	static var GC_TRIM:Int = 2048;

	var frameOpen:Bool = false;

	var noteGeneration:Int = 0;

	var parent(default, null):NoteSystem;

	function new(parent:NoteSystem) {
		this.parent = parent;
		inactiveVirtualNotes = new Stack<VirtualNote>();
		inactiveVirtualSusses = new Stack<VirtualSustain>();
		virtualNoteSlots = [];
		virtualSustainSlots = [];
		noteStore = [];
		sustainStore = [];
	}

	static inline function ensureSlotCapacity<T>(arr:Array<T>, local:Int):Void {
		if (local < arr.length)
			return;
		var cap = arr.length;
		if (cap < 256)
			cap = 256;
		while (cap <= local) {
			var next = cap + (cap >> 1);
			if (next <= cap) {
				cap = local + 1;
				break;
			}
			cap = next;
		}
		arr.resize(cap);
	}

	function getNote(id:Int, cmd:MetaNoteCmd, index:Int64):VirtualNote {
		var slot = Int64.toInt(index);
		if (slot < slotBase)
			rebaseUp(slot);
		var local = slot - slotBase;

		var obj:VirtualNote = null;
		if (local < virtualNoteSlots.length)
			obj = virtualNoteSlots[local];

		if (obj == null) {
			obj = inactiveVirtualNotes.pop();
			if (obj == null) {
				obj = new VirtualNote(0, 0, 0);
			}
			obj.onFreeStack = false;
			ensureSlotCapacity(virtualNoteSlots, local);
			virtualNoteSlots[local] = obj;
		}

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
		var local = Int64.toInt(index) - slotBase;
		if (local < 0 || local >= virtualNoteSlots.length)
			return null;
		var obj = virtualNoteSlots[local];
		return obj == null ? null : obj.ref;
	}

	function getSustain(id:Int, n:MetaNote, index:Int64):VirtualSustain {
		var slot = Int64.toInt(index);
		if (slot < slotBase)
			rebaseUp(slot);
		var local = slot - slotBase;

		var obj:VirtualSustain = null;
		if (local < virtualSustainSlots.length)
			obj = virtualSustainSlots[local];

		if (obj == null) {
			obj = inactiveVirtualSusses.pop();
			if (obj == null)
				obj = new VirtualSustain(-9999, -9999, 0, 0);
			obj.onFreeStack = false;
			ensureSlotCapacity(virtualSustainSlots, local);
			virtualSustainSlots[local] = obj;
		}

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
		var slot = Int64.toInt(index);
		var local = slot - slotBase;
		if (local >= 0 && local < virtualNoteSlots.length) {
			var obj = virtualNoteSlots[local];
				if (obj != null && (obj.ref == null || !MetaNote.sameFields(obj.ref,
					cmd.position, cmd.duration, cmd.index, cmd.type, cmd.lane))) {
				if (parent.noteSpawner != null)
					parent.noteSpawner.recycleWindowForEdit();
				else
					recycleNoteAt(index);
				return;
			}
		}
		recycleNoteAt(index);
	}

	function recycleNoteAt(index:Int64) {
		var local = Int64.toInt(index) - slotBase;
		if (local >= 0 && local < virtualNoteSlots.length) {
			var obj = virtualNoteSlots[local];
			if (obj != null) {
				if (!obj.onFreeStack) {
					obj.onFreeStack = true;
					inactiveVirtualNotes.push(obj);
				}
				virtualNoteSlots[local] = null;
			}
		}
	}

	function putSustain(cmd:MetaNoteCmd, index:Int64) {
		var slot = Int64.toInt(index);
		var local = slot - slotBase;
		if (local >= 0 && local < virtualSustainSlots.length) {
			var obj = virtualSustainSlots[local];
			if (obj != null && (obj.ref == null || obj.ref.ref == null
				|| !MetaNote.sameFields(obj.ref.ref, cmd.position, cmd.duration,
					cmd.index, cmd.type, cmd.lane))) {
				if (parent.noteSpawner != null)
					parent.noteSpawner.recycleWindowForEdit();
				else
					recycleSustainAt(index);
				return;
			}
		}
		recycleSustainAt(index);
	}

	function recycleSustainAt(index:Int64) {
		var local = Int64.toInt(index) - slotBase;
		if (local >= 0 && local < virtualSustainSlots.length) {
			var obj = virtualSustainSlots[local];
			if (obj != null) {
				obj.ref = null;
				if (!obj.onFreeStack) {
					obj.onFreeStack = true;
					inactiveVirtualSusses.push(obj);
				}
				virtualSustainSlots[local] = null;
			}
		}
	}

	function recycleWindowRange(lo:Int64, hi:Int64) {
		var i = Int64.toInt(lo);
		var end = Int64.toInt(hi);
		while (i < end) {
			recycleNoteAt(i);
			recycleSustainAt(i);
			i++;
		}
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

		var windowNow = 0;
		if (parent.noteSpawner != null)
			windowNow = parent.noteSpawner.windowNoteCount();
		if (windowNow < 0)
			windowNow = 0;
		var keepVirtual = windowNow + 1024;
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
		var count = Int64.toInt(Int64.sub(top, bottom));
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

	function rebaseUp(globalBottom:Int) {
		var padding = slotBase - globalBottom;
		if (padding <= 0)
			return;
		padHead(virtualNoteSlots, padding);
		padHead(virtualSustainSlots, padding);
		slotBase = globalBottom;
	}

	static function padHead<T>(arr:Array<T>, padding:Int) {
		var live = arr.length;
		arr.resize(live + padding);
		var i = live - 1;
		while (i >= 0) {
			arr[i + padding] = arr[i];
			--i;
		}
		var k = 0;
		while (k < padding) {
			arr[k] = null;
			++k;
		}
	}

	function compactSlots(windowBottom:Int64, windowTop:Int64) {
		var bottom = Int64.toInt(windowBottom);
		var top = Int64.toInt(windowTop);
		var dead = bottom - slotBase;
		var live = top - bottom;
		if (dead <= 0 || live < 0 || dead <= live)
			return;

		var noteSrc = bottom - slotBase;
		var susSrc = bottom - slotBase;
		if (virtualNoteSlots.length < live)
			virtualNoteSlots.resize(live);
		if (virtualSustainSlots.length < live)
			virtualSustainSlots.resize(live);
		var i = 0;
		while (i < live) {
			virtualNoteSlots[i] = (noteSrc + i < virtualNoteSlots.length) ? virtualNoteSlots[noteSrc + i] : null;
			virtualSustainSlots[i] = (susSrc + i < virtualSustainSlots.length) ? virtualSustainSlots[susSrc + i] : null;
			i++;
		}
		virtualNoteSlots.resize(live);
		virtualSustainSlots.resize(live);
		slotBase = bottom;
	}

	function reset() {
		prevNoteCount = noteStore.length;
		prevSustainCount = sustainStore.length;
		noteSlot = 0;
		sustainSlot = 0;
		frameOpen = false;
		noteGeneration++;

		slotBase = 0;
		inactiveVirtualNotes = new Stack<VirtualNote>();
		for (i in 0...virtualNoteSlots.length) {
			var obj = virtualNoteSlots[i];
			if (obj != null) {
				obj.onFreeStack = false;
				inactiveVirtualNotes.push(obj);
				virtualNoteSlots[i] = null;
			}
		}
		virtualNoteSlots.resize(0);

		inactiveVirtualSusses = new Stack<VirtualSustain>();
		for (i in 0...virtualSustainSlots.length) {
			var obj = virtualSustainSlots[i];
			if (obj != null) {
				obj.onFreeStack = false;
				obj.ref = null;
				inactiveVirtualSusses.push(obj);
				virtualSustainSlots[i] = null;
			}
		}
		virtualSustainSlots.resize(0);
	}
}
