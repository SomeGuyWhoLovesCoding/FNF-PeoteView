package underlying.rhythm;

import tooling.Stack;
import underlying.rhythm.NoteVB.VirtualNote;
import underlying.rhythm.NoteVB.VirtualSustain;

@:publicFields
class NotePool {
	var inactiveVirtualNotes(default, null):Stack<VirtualNote>;
	var inactiveVirtualSusses(default, null):Stack<VirtualSustain>;

	// Slots currently shown in the note window. Every field of a virtual note
	// is rebuilt from the chart on each update, and spam skip emission is
	// anchored at the window start, so the emitted ids change every frame.
	// Keying slots by id would allocate a new hash entry per visible note
	// every frame. Instead, all slots are returned to the inactive stacks at
	// the start of the next note update and reused without allocation.
	var activeVirtualNotes:Array<VirtualNote>;
	var activeVirtualSusses:Array<VirtualSustain>;

	var noteStore(default, null):Array<Note>;
	var sustainStore(default, null):Array<Sustain>;

	var noteSlot:Int = 0;
	var sustainSlot:Int = 0;
	var prevNoteCount:Int = 0;
	var prevSustainCount:Int = 0;

	static inline var MAX_WINDOW_RESERVE:Int = 4000000;

	var frameOpen:Bool = false;

	var noteGeneration:Int = 0;

	var parent(default, null):NoteSystem;

	function new(parent:NoteSystem) {
		this.parent = parent;
		inactiveVirtualNotes = new Stack<VirtualNote>();
		inactiveVirtualSusses = new Stack<VirtualSustain>();
		activeVirtualNotes = [];
		activeVirtualSusses = [];
		noteStore = [];
		sustainStore = [];
	}

	function getNote(id:Int, cmd:MetaNoteCmd, index:Int64):VirtualNote {
		var obj = inactiveVirtualNotes.pop();
		if (obj == null) {
			obj = new VirtualNote(0, 0, 0);
		}
		obj.onFreeStack = false;
		activeVirtualNotes.push(obj);

		obj.initialAlpha = Note.defaultAlpha;
		obj.addedAlpha = 0;
		obj.notesInOne = 1;
		if (obj.ref == null)
			obj.ref = new MetaNote(cmd.position, cmd.duration, cmd.index, cmd.type, cmd.lane);
		obj.ref.setFields(cmd.position, cmd.duration, cmd.kind);
		obj.renderPos = cmd.renderPosition;
		return obj;
	}

	function getSustain(id:Int, n:MetaNote, index:Int64):VirtualSustain {
		var obj = inactiveVirtualSusses.pop();
		if (obj == null)
			obj = new VirtualSustain(-9999, -9999, 0, 0);
		obj.onFreeStack = false;
		activeVirtualSusses.push(obj);

		obj.alpha = Sustain.defaultAlpha;
		obj.ref = null;
		obj.w = 0;
		obj.length = 0;
		obj.speed = parent.parent.scrollSpeed;
		obj.scale = 1;
		obj.r = 0;
		return obj;
	}

	function recycleActiveVirtual() {
		var notes = activeVirtualNotes;
		var i = notes.length;
		while (i > 0) {
			var obj = notes[--i];
			if (obj != null && !obj.onFreeStack) {
				obj.onFreeStack = true;
				inactiveVirtualNotes.push(obj);
			}
		}
		notes.resize(0);

		var sustains = activeVirtualSusses;
		i = sustains.length;
		while (i > 0) {
			var obj = sustains[--i];
			if (obj != null) {
				obj.ref = null;
				if (!obj.onFreeStack) {
					obj.onFreeStack = true;
					inactiveVirtualSusses.push(obj);
				}
			}
		}
		sustains.resize(0);
	}

	function beginNoteWindow() {
		recycleActiveVirtual();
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
		activeVirtualNotes = null;
		activeVirtualSusses = null;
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
		recycleActiveVirtual();
	}
}
