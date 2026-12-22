package underlying.rhythm;

import tooling.Stack;
import underlying.rhythm.NoteVB.VirtualNote;
import underlying.rhythm.NoteVB.VirtualSustain;

/**
	The pool of the note system.
	I'm proud of this class, it is the most efficient way to handle notes and sustains when working with peote-view.
	It uses sparse arrays indexed by global note index for O(1) lookup of active notes and sustains.
	Inactive objects are stored in free lists for efficient object reuse.
	When a note or sustain is needed, it checks if it is already allocated at that index. If not, it pops from the inactive list or creates a new one.
	When a note or sustain is no longer needed, it is reset and pushed to its respective inactive list.
	This approach eliminates constant object allocation/destruction, providing a significant performance boost.
	It also allows for direct access to notes and sustains by their global note index.
	This is a very important class for the note system, and it is used in the NoteSystem class to manage all active and pooled notes/sustains.
	@since Development
**/
@:publicFields
class NotePool {
	var inactiveVirtualNotes(default, null):Stack<VirtualNote>;
	var inactiveVirtualSusses(default, null):Stack<VirtualSustain>;

	// Sparse slots indexed by global note index — the VirtualNote /
	// VirtualSustain currently bound to each chart note (null = inactive).
	// While a note stays visible, drawNote() rebinds the SAME object every
	// frame (zero steady-state allocation); on despawn putNote/putSustain
	// push the object back onto the free stacks for other notes to reuse.
	var virtualNoteSlots:SparseSlotTable<VirtualNote>;
	var virtualSustainSlots:SparseSlotTable<VirtualSustain>;
	var recycleNoteBuf:Array<VirtualNote> = [];
	var recycleSustainBuf:Array<VirtualSustain> = [];

	// =================================================================
	//  F19: the index-ordered element store (tier-2 rework)
	// =================================================================
	// The pooled Note/Sustain ELEMENTS now live in two persistent arrays
	// where the ARRAY SLOT IS THE DRAW-ORDER INDEX — the exact order the
	// render loops emit virtual notes/sustains (which is also the order
	// the note buffer feeds the sustain buffer: every sustain element is
	// added to its buffer AFTER the whole note store, so the sustain
	// buffer sits directly behind the note buffer in GPU element order).
	//
	// Why: the old tier-2 pool (free stacks + active arrays) recycled
	// GPU elements per frame through addElement/removeElement — the
	// buffer-level bookkeeping churn that left orphaned elements parked
	// in the buffers between edits (the ~0.5 MB/s growth on the 2.35M
	// spam chart). In this store an element is addElement-ed EXACTLY
	// ONCE (when the store grows to its slot) and NEVER removed:
	//   - acquireNote()/acquireSustain() return store[orderCounter++]
	//     (growing the store on demand) — in-place property writes
	//     follow, which is all rendering ever was;
	//   - endFrame() PARKS every element beyond this frame's order
	//     count off-screen (x=-9999, w=0, alpha 0) instead of removing
	//     it — no buffer mutation, no orphan can exist;
	//   - dispose()/reset() drop the whole store — nothing per-element.
	//
	// The store only ever grows to the chart's high-water mark of
	// simultaneous visible elements (the folded AO sprite count), and
	// every slot below the current count is live — no gaps, no free
	// list, no generation churn beyond the existing F9 counter.

	// The persistent element stores (see the F19 block above). The old
	// free stacks / active arrays are GONE — every element lives in its
	// store for the pool's whole lifetime.
	var noteStore(default, null):Array<Note>;
	var sustainStore(default, null):Array<Sustain>;

	// Frame-sync counters: how many slots were used last frame vs. this frame.
	var noteSlot:Int = 0;
	var sustainSlot:Int = 0;
	var prevNoteCount:Int = 0;
	var prevSustainCount:Int = 0;

	// Virtual-note stack trim only (NOT buffer elements): a density
	// collapse can leave >100K inactive VirtualNote objects parked in
	// the free stacks, so their backing storage is trimmed. Elements in
	// notesBuf/sustainsBuf are never removed — see endFrame().
	static var GC_TRIM:Int = 2048;

	// F1: true between beginFrame() and endFrame(). endFrame() must run
	// exactly once per beginFrame() EVEN IF a render loop threw midway —
	// renderNotes() wraps the loops in try/catch and calls endFrame() in
	// its "finally" path; this flag is the safety net that makes a missed
	// bracket (or a future caller) self-heal instead of permanently
	// desyncing the counters (the "element leak forever after" bug).
	var frameOpen:Bool = false;

	// F9: bumped on every pool reset (seek / playback jump) so holders of
	// pooled sprites (Receptor.noteToHit_sprite) can detect that the
	// pool's bindings were invalidated. The sprite object may be the same
	// after the jump — the generation proves it still belongs to the
	// same acquire.
	var noteGeneration:Int = 0;

	var parent(default, null):NoteSystem;

	/**
	 * Initializes the NotePool with parent reference and empty arrays.
	 * @param parent The NoteSystem instance that owns this pool.
	 */
	function new(parent:NoteSystem) {
		this.parent = parent;
		inactiveVirtualNotes = new Stack<VirtualNote>();
		inactiveVirtualSusses = new Stack<VirtualSustain>();
		virtualNoteSlots = new SparseSlotTable<VirtualNote>();
		virtualSustainSlots = new SparseSlotTable<VirtualSustain>();
		// F19: the element stores are the only note/sustain element owners.
		noteStore = [];
		sustainStore = [];
	}

	/**
	 * Gets or creates a VirtualNote for the given index.
	 * Reuses inactive notes from the pool if available, otherwise creates a new one.
	 * The slot's MetaNote is a stable render buffer: it is allocated once
	 * per pool object and refilled from the flat MetaNoteCmd each frame.
	 * @param id The note sprite ID (unused in current implementation).
	 * @param cmd The flat feed record for this note.
	 * @param index The global note index for array access.
	 * @return The allocated VirtualNote at the given index.
	 */
	function getNote(id:Int, cmd:MetaNoteCmd, index:Int64):VirtualNote {
		// Fast path: this global index was drawn last frame and is still
		// visible — reuse the same object in place. Zero allocation.
		var obj = virtualNoteSlots.get(index);

		if (obj == null) {
			obj = inactiveVirtualNotes.pop();
			if (obj == null) {
				obj = new VirtualNote(0, 0, 0);
			}
			obj.onFreeStack = false; // F2: leaving the stack
			virtualNoteSlots.set(index, obj);
		}

		obj.initialAlpha = Note.defaultAlpha;
		obj.addedAlpha = 0;
		obj.notesInOne = 1;
		// Stable per-slot MetaNote: allocate only the first time this
		// pooled object takes a slot, then refill in place. The spawner's
		// one MetaNoteCmd is a flat feed, not a retained reference.
		if (obj.ref == null)
			obj.ref = new MetaNote(cmd.position, cmd.duration, cmd.index, cmd.type, cmd.lane);
		obj.ref.setFields(cmd.position, cmd.duration, cmd.kind);
		obj.renderPos = cmd.renderPosition;
		return obj;
	}

	/**
	 * The note bound to a global index by the previous frame's draw pass,
	 * or null when nothing is bound there. The spawner uses it to skip a
	 * chart read for a note that is still on screen unchanged.
	 *
	 * A live binding is proof the chart note at that index did not change:
	 * every chart mutation (edit, undo, paste, delete) recycles the window's
	 * bindings through the light reset, and a seek/jump through reset().
	 * Only a plain scroll keeps bindings alive.
	**/
	inline function peekNote(index:Int64):MetaNote {
		var obj = virtualNoteSlots.get(index);
		return obj == null ? null : obj.ref;
	}

	/**
	 * Gets or creates a VirtualSustain for the given index.
	 * Reuses inactive sustains from the pool if available, otherwise creates a new one.
	 * @param id The sustain sprite ID (unused in current implementation).
	 * @param n The underlying meta note to reference.
	 * @param index The global note index for array access.
	 * @return The allocated VirtualSustain at the given index.
	 */
	function getSustain(id:Int, n:MetaNote, index:Int64):VirtualSustain {
		var obj = virtualSustainSlots.get(index);

		if (obj == null) {
			obj = inactiveVirtualSusses.pop();
			if (obj == null)
				obj = new VirtualSustain(-9999, -9999, 0, 0);
			obj.onFreeStack = false; // F2: leaving the stack
			virtualSustainSlots.set(index, obj);
		}

		// F10: full field reset on EVERY path (mirroring getNote's
		// discipline), not just alpha. The slow path returns an object whose
		// ref was nulled at recycle time; leaving the other fields stale
		// made a slot binding half-initialised between here and drawNote's
		// sustain tail, and any early return in between surfaced garbage.
		obj.alpha = Sustain.defaultAlpha;
		obj.ref = null;
		obj.w = 0;
		obj.length = 0;
		obj.speed = parent.parent.scrollSpeed;
		obj.scale = 1;
		obj.r = 0;
		return obj;
	}

	/**
	 * Deactivates the note binding at `index` and returns it to the inactive
	 * pool (F14: what actually happens — the binding's slot is cleared and
	 * the object pushed to the free stack; no visual property is touched and
	 * no GPU state is affected. The next getNote at this index rebinds a
	 * slot in place or pops from the stack).
	 *
	 * F4: the caller passes the note it OBSERVED at `index` — if the binding
	 * in the slot was made for a different note, a structural edit (add /
	 * remove / paste / undo) has shifted global indexes since the binding
	 * was made, and recycling just this slot would park the OTHER shifted
	 * bindings in the strip. In that case the whole window strip is
	 * recycled instead (same logic as the light-reset edge recycler).
	 */
	function putNote(cmd:MetaNoteCmd, index:Int64) {
		var obj = virtualNoteSlots.get(index);
		// Field check: note reads build a fresh wrapper on every call, so
		// object identity is never stable. A field mismatch means the chart
		// shifted under us since this binding was made. A null ref is a
		// half-recycled binding — treated as a mismatch (strip recycle is the
		// conservative action).
		if (obj != null && (obj.ref == null || !MetaNote.sameFields(obj.ref,
				cmd.position, cmd.duration, cmd.index, cmd.type, cmd.lane))) {
			// Structural edit: recycle the whole affected strip. The spawner
			// knows the window; route through it.
			if (parent.noteSpawner != null)
				parent.noteSpawner.recycleWindowForEdit();
			else
				recycleNoteAt(index);
			return;
		}
		recycleNoteAt(index);
	}

	/**
	 * Recycles the VirtualNote binding at a global index — the shared body
	 * of putNote and the light-reset edge recycler. Returns the binding to
	 * the free stack and clears its slot WITHOUT touching any GPU state;
	 * the next getNote at this index rebinds a slot in place (or pops from
	 * the stack this just fed).
	 */
	function recycleNoteAt(index:Int64) {
		var obj = virtualNoteSlots.remove(index);
		if (obj != null) {
			// Keep obj.ref: it is the slot's stable MetaNote render
			// buffer, reused when this pooled object takes a slot again.
			// F2: refuse a duplicate push — an object already on the
			// free stack must never be pushed again (two slots aliasing
			// one object was the reset()-after-edit duplicate leak).
			if (!obj.onFreeStack) {
				obj.onFreeStack = true;
				inactiveVirtualNotes.push(obj);
			}
		}
	}

	/**
	 * Deactivates the sustain binding at `index` and returns it to the
	 * inactive pool (same recycle semantics as putNote — F14). Carries the
	 * same F4 structural-edit identity check as putNote: on a mismatch, the
	 * whole window strip is recycled instead of this one slot.
	 */
	function putSustain(cmd:MetaNoteCmd, index:Int64) {
		var obj = virtualSustainSlots.get(index);
		// Sustain bindings store no MetaNote (their ref is the VirtualNote of
		// the head note), so the identity check compares via the value fields,
		// since File.getNote() returns a fresh wrapper every call (see
		// putNote). A null link means the binding is half-recycled — treated as
		// a mismatch and strip-recycled.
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

	/**
	 * Recycles the VirtualSustain binding at a global index — the shared
	 * body of putSustain and the light-reset edge recycler.
	 */
	function recycleSustainAt(index:Int64) {
		var obj = virtualSustainSlots.remove(index);
		if (obj != null) {
			obj.ref = null; // drop the VirtualNote ref early
			// F2: refuse a duplicate push (see recycleNoteAt).
			if (!obj.onFreeStack) {
				obj.onFreeStack = true;
				inactiveVirtualSusses.push(obj);
			}
		}
	}

	/**
	 * LIGHT-RESET WINDOW RECYCLE (v3.8.7 — the memory leak fix).
	 *
	 * The light chart-mutation path (NoteSystem.onChartMutated →
	 * resetNotes(lightReset)) re-derives the window by binary search —
	 * O(log n) — instead of walking the cull loops. The cull loops'
	 * putNote/putSustain recycle a slot binding the moment it leaves the
	 * window; a BINARY SEARCH never walks those indexes — and a
	 * structural edit INSIDE the window (insert/remove between bottom
	 * and top) doesn't even move the edges: every in-window global index
	 * above the edit point shifts by ±1 while its binding stays parked
	 * in the old slot. Parked bindings are the leak:
	 *
	 *   1. their free-stack entries never return — the pool compensates
	 *      by allocating a fresh VirtualNote/VirtualSustain on the next
	 *      rebind, so the object count grows toward "one per slot key
	 *      ever touched" over an editing session instead of staying
	 *      window-sized (the regression v3.8.6's lightReset introduced);
	 *   2. worse, a parked binding's ref keeps rooting a MetaNote the
	 *      edit may have ERASED (remove/undo) — a stale pointer that
	 *      survives until its slot key is re-bound by pure luck.
	 *
	 * This recycles the ENTIRE old window strip [lo, hi) — both edges
	 * and every in-between slot a structural edit may have shifted.
	 * Cost: O(window size), a few dozen pushes — never O(chart length),
	 * and no GPU buffer is touched. The next frame's processNotes
	 * rebinds the current window entirely from the free stack: zero
	 * allocations, every ref freshly bound to the note now living at
	 * that global index. This is exactly what the old notePool.reset()
	 * guaranteed (free stacks rebuilt from ALL slots), minus the
	 * notesBuf clear / receptor re-add / full re-upload.
	 *
	 * @param lo old window bottom
	 * @param hi old window top
	 */
	function recycleWindowRange(lo:Int64, hi:Int64) {
		if (Int64.compare(lo, hi) >= 0)
			return;
		// Only live bindings are visited; a global id span of billions costs
		// O(live notes), not O(hi - lo).
		recycleNoteBuf.resize(0);
		virtualNoteSlots.extractRange(lo, hi, recycleNoteBuf);
		for (obj in recycleNoteBuf) {
			if (!obj.onFreeStack) {
				obj.onFreeStack = true;
				inactiveVirtualNotes.push(obj);
			}
		}
		recycleNoteBuf.resize(0);
		recycleSustainBuf.resize(0);
		virtualSustainSlots.extractRange(lo, hi, recycleSustainBuf);
		for (obj in recycleSustainBuf) {
			obj.ref = null;
			if (!obj.onFreeStack) {
				obj.onFreeStack = true;
				inactiveVirtualSusses.push(obj);
			}
		}
		recycleSustainBuf.resize(0);
	}


	// =================================================================
	//  Peote Note / Sustain element pool  (GPU-buffer-persistent)
	// =================================================================

	/**
	 * Called at the start of each render frame.
	 * Resets the acquire counters so slots are filled from 0.
	 * F1: marks the frame open — endFrame() must run exactly once after
	 * this, whatever happens in between (see frameOpen).
	 */
	inline function beginFrame() {
		noteSlot = 0;
		sustainSlot = 0;
		frameOpen = true;
	}

	/**
	 * Acquire the pooled Note at the NEXT order index (F19). The store's
	 * slot IS the draw order: the render loops acquire sequentially, so
	 * store[0..noteSlot) is exactly this frame's emission order. The
	 * element is already inside `notesBuf` — it was added once when the
	 * store grew to this slot — so acquiring is an index bump plus a
	 * lazy grow; all rendering is in-place property writes afterwards.
	 */
	function acquireNote():Note {
		var slot = noteSlot++;
		if (slot < noteStore.length)
			return noteStore[slot];
		// Grow the store by exactly one. The element is added to the
		// buffer ONCE here and is NEVER removed: the store only grows to
		// the chart's high-water mark of simultaneously visible elements.
		// Park it until this frame's writes.
		var note = new Note(0, 0, 0, 0, NoteSystem.typeToHandle[0]);
		note.x = -9999;
		note.y = -9999;
		note.initialAlpha = 0;
		note.addedAlpha = 0;
		NoteSystem.notesBuf.addElement(note);
		noteStore.push(note);
		return note;
	}

	/**
	 * Acquire the pooled Sustain at the NEXT order index (F19). Same
	 * contract as acquireNote. Every sustain element joins sustainsBuf
	 * only through this growth path, which runs strictly AFTER the note
	 * render pass — so in element order the sustain buffer's contents
	 * sit directly behind the note buffer's, the intended layering.
	 */
	function acquireSustain():Sustain {
		var slot = sustainSlot++;
		if (slot < sustainStore.length)
			return sustainStore[slot];
		// Same add-once contract as acquireNote. F21: only position is
		// parked — w is rewritten by the sustain render loop, h is
		// clip-derived (changeID's cache).
		var sustain = new Sustain(-9999, -9999, 0, 0, NoteSystem.typeToHandle[0], 0, 1, 1, 0);
		sustain.x = -9999;
		sustain.y = -9999;
		NoteSystem.sustainsBuf.addElement(sustain);
		sustainStore.push(sustain);
		return sustain;
	}

	/**
	 * Called at the end of each render frame (F19 semantics, F21 fix).
	 *
	 * Every element BEYOND this frame's order count is PARKED off-screen.
	 * Elements are NEVER removed from the buffers: each one is
	 * addElement-ed exactly once when the store grows, and the store only
	 * grows to the chart's high-water mark of simultaneously visible
	 * elements. There is no per-frame removeElement / autoShrink churn —
	 * a shrink reallocs the GL buffer and re-uploads it, which is the
	 * buffer stutter this replaces. A song change or a full reset clears
	 * the buffers once (NotePool.reset / dispose), as before.
	 *
	 * F21: parking may ONLY write fields the render loops UNCONDITIONALLY
	 * rewrite on the next acquire — x/y and the alphas for Notes, x/y/w
	 * for Sustains. It must NEVER touch w/h (or any clip-derived field)
	 * of a Note: toNote()'s clip cache treats (handle, id, mania, COLOR)
	 * as a proof that the clip is STILL APPLIED, and the clip is the only
	 * writer of w/h/ox/oy. Parking used to zero w/h behind that cache;
	 * when the store shrank and grew again, a re-acquired element whose
	 * cache key matched its previous life early-returned from toNote()
	 * and kept w=h=0 — the note was in the buffer, positioned, and
	 * INVISIBLE (the "half the notes missing, sparsely" report on the
	 * 2.35M spam chart, where the folded window count swings wildly and
	 * park/reactivate cycles are constant). Sustain.changeID() has the
	 * same cache shape (h never gets rewritten by the render loop), so
	 * sustains never get their h parked either; x=-9999 alone is off-
	 * screen for both.
	 *
	 * F1: robust against a mid-render exception — the counters are
	 * wherever the interrupted loop left them, and everything past them
	 * parks identically. The frameOpen flag keeps a double endFrame a
	 * no-op.
	 */
	function endFrame() {
		if (!frameOpen)
			return;
		frameOpen = false;

		// A density collapse (leaving the spam section, a seek to a sparse
		// part) can leave >100K inactive VirtualNote objects — and their
		// MetaNote refs — rooted forever in the free stacks. Keep only the
		// current spawn window plus a small reuse cache.
		var windowNow = virtualNoteSlots != null ? virtualNoteSlots.count : 0;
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
		// Stack.pop() leaves the backing array at its high-water size; rebuild
		// the stacks when a large tail was dropped so the 150K-slot storage
		// goes away too (not just the objects).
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

		// Park only the elements that were live LAST frame and are not
		// acquired this frame — [noteSlot, prevNoteCount). Elements at or
		// above prevNoteCount were never acquired this round (new
		// elements are created parked), so this is O(count swing), never
		// O(store peak). Only the fields renderVirtualNotes rewrites
		// unconditionally next frame are parked.
		var n = noteStore.length;
		var parkEnd = prevNoteCount < n ? prevNoteCount : n;
		var i = noteSlot;
		while (i < parkEnd) {
			var note = noteStore[i];
			if (note.x != -9999) { // already parked — skip the write
				note.x = -9999;
				note.y = -9999;
				note.initialAlpha = 0;
				note.addedAlpha = 0;
			}
			i++;
		}
		prevNoteCount = noteSlot;

		// Park the unused tail of the sustain store. w IS parked here —
		// the sustain render loop unconditionally rewrites w every
		// acquire — but h is a clip-derived field owned by changeID()
		// (same cache discipline as Note), so it stays untouched.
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

	/**
	 * Cleans up all pool arrays and references for garbage collection.
	 * F5: the teardown ORDER matters. The caller clears the static GPU
	 * buffers afterwards (NoteSystem.dispose does notesBuf.clear() /
	 * sustainsBuf.clear()), which resets every contained element's bytePos
	 * to -1. To keep a stale pooled Note from being rooted by anything
	 * that outlives this teardown (a Receptor field, a cached sprite
	 * reference), every reference the pool itself holds is dropped here —
	 * the whole element store, the free stacks, the slots — so the
	 * elements become collectable the moment the last external ref goes
	 * away. Receptor fields are nulled by Strumline.dispose AFTER the
	 * buffers clear (see the reordered NoteSystem.dispose).
	 * F19: the store dies as ONE unit — no per-element buffer surgery,
	 * because the elements never leave the buffers between frames; the
	 * buffers' own clear() is what ends their GPU residency.
	 */
	function dispose() {
		noteStore = null;
		sustainStore = null;
		inactiveVirtualNotes = null;
		inactiveVirtualSusses = null;
		virtualNoteSlots = null;
		virtualSustainSlots = null;
		recycleNoteBuf = null;
		recycleSustainBuf = null;
		frameOpen = false;
	}

	// =================================================================
	//  Element-buffer growth (dense windows)
	// =================================================================

	/**
	 * Seeds the growth step of an element buffer so its NEXT growth jumps
	 * straight at the size a dense window needs.
	 *
	 * peote's Buffer.addElement grows by its grow size (256 here), and
	 * EVERY growth is a full changeBufferSize: a fresh byte block, a NEW
	 * GLBufferPointer allocation for EVERY element already inside, and a
	 * delete/create/bufferData on the GL buffer. Reaching a dense editor
	 * window one 256-slot block at a time therefore costs hundreds of GPU
	 * buffer rebuilds and millions of pointer allocations — the hitch
	 * when a dense chart section is scrolled into view.
	 *
	 * This allocates NOTHING: it only decides how far the next real
	 * growth jumps, turning that stack of rebuilds into one.
	**/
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

	// Growth targets recorded by reserveWindow and applied on an editor
	// STILL frame (applyPendingGrowth) so a buffer rebuild — the one full
	// GL reallocation in this system — never lands in the middle of a
	// scroll through a dense section.
	var pendingNoteGrow:Int = 0;
	var pendingSustainGrow:Int = 0;

	/**
	 * Pre-sizes the element buffers for the window being rendered. The
	 * window's note count is the worst case for sprite count (ambient-
	 * occlusion folding only ever draws fewer). The target grows
	 * geometrically (at most a few times the store already allocated),
	 * so a dense section costs a handful of buffer rebuilds instead of
	 * one per 256 sprites.
	 *
	 * Two things happen here:
	 *   1. the buffer's growth SIZE is seeded, so a growth that becomes
	 *      unavoidable mid-scroll is one big step, not a 256-slot trickle;
	 *   2. the demand is recorded, so the editor can do the rebuild on the
	 *      next still frame instead (applyPendingGrowth).
	**/
	function reserveWindow(bottom:Int64, top:Int64) {
		var span = Int64.sub(top, bottom);
		if (span <= 0)
			return;
		// Global ids can span billions while the live window holds far fewer
		// notes (skipped dense runs). Saturate instead of overflowing toInt.
		var count = span > Int64.ofInt(0x3fffffff) ? 0x3fffffff : Int64.toInt(span);
		var noteTarget = count > noteStore.length * 3 + 1024 ? noteStore.length * 3 + 1024 : count;
		var susTarget = count > sustainStore.length * 3 + 1024 ? sustainStore.length * 3 + 1024 : count;
		reserveNoteGrowth(NoteSystem.notesBuf, noteTarget);
		reserveSustainGrowth(NoteSystem.sustainsBuf, susTarget);
		if (noteTarget > pendingNoteGrow)
			pendingNoteGrow = noteTarget;
		if (susTarget > pendingSustainGrow)
			pendingSustainGrow = susTarget;
	}

	/**
	 * Grows the element buffers to the recorded demand NOW. Meant for an
	 * editor STILL frame only: the rebuild is a full GL buffer
	 * reallocation plus a pointer allocation per element, so paying it
	 * while nothing moves is invisible, while paying it mid-scroll is the
	 * one-second hitch in a dense section.
	**/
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

	/**
	 * Rewinds the pool for a song-position jump (F19 semantics).
	 *
	 * The elements STAY in the buffers: they are added once at acquire
	 * and are never removed. Only the ORDER counters rewind to zero and
	 * the old frame's virtual bindings return to the free stacks.
	 * prevNoteCount / prevSustainCount are set to the store lengths so
	 * the next endFrame() parks every old element the new window did not
	 * re-acquire. Receptors were addElement-ed first at construction and
	 * stay ahead of the store's elements in the buffer order.
	 */
	function reset() {
		prevNoteCount = noteStore.length;
		prevSustainCount = sustainStore.length;
		noteSlot = 0;
		sustainSlot = 0;
		frameOpen = false; // a reset mid-bracket re-closes the frame state
		noteGeneration++; // F9: invalidate every cached sprite reference

		// Rebuild the free stacks from the live slot tables so recycled
		// virtual objects survive the jump instead of being orphaned. The
		// tables hold each live binding once, so no duplicate can be pushed.
		inactiveVirtualNotes = new Stack<VirtualNote>();
		recycleNoteBuf.resize(0);
		virtualNoteSlots.extractAll(recycleNoteBuf);
		for (obj in recycleNoteBuf) {
			obj.onFreeStack = false; // fresh stack — object was only in a slot
			// Keep obj.ref (stable slot MetaNote buffer; refilled on reuse).
			inactiveVirtualNotes.push(obj);
		}
		recycleNoteBuf.resize(0);

		inactiveVirtualSusses = new Stack<VirtualSustain>();
		recycleSustainBuf.resize(0);
		virtualSustainSlots.extractAll(recycleSustainBuf);
		for (obj in recycleSustainBuf) {
			obj.onFreeStack = false;
			obj.ref = null;
			inactiveVirtualSusses.push(obj);
		}
		recycleSustainBuf.resize(0);
	}
}

/**
 * Sparse global-index slot table backed by Array<Array<Int>> pages. The
 * outer index is the global note id's 1024-slot page relative to basePage;
 * the inner index is the offset inside that page. Hot get/set/remove paths
 * are plain array indexing, so they stay fast for global ids above 2^31
 * and near 2^48. Dense live arrays support O(live) window recycling
 * without walking empty global id ranges.
**/
private class SparseSlotTable<T> {
	static inline var PAGE_SHIFT:Int = 10;
	static inline var PAGE_SIZE:Int = 1 << PAGE_SHIFT;
	static inline var PAGE_MASK:Int = PAGE_SIZE - 1;
	static var MAX_PAGE:Int64 = Int64.ofInt(0x3fffffff);

	var pages:Array<Array<Int>>;
	var basePage:Int64;
	var vals:Array<T>;
	var keyHi:Array<Int>;
	var keyLo:Array<Int>;
	public var count(default, null):Int = 0;

	public function new() {
		pages = [];
		basePage = Int64.ofInt(0);
		vals = [];
		keyHi = [];
		keyLo = [];
	}

	inline function relativePage(index:Int64):Int {
		var rel = Int64.sub(index >> PAGE_SHIFT, basePage);
		if (rel < 0 || rel > MAX_PAGE)
			return -1;
		return Int64.toInt(rel);
	}

	public inline function get(index:Int64):Null<T> {
		var rel = relativePage(index);
		if (rel < 0 || rel >= pages.length)
			return null;
		var p = pages[rel];
		if (p == null)
			return null;
		var off = index.low & PAGE_MASK;
		if (off >= p.length)
			return null;
		var slot = p[off];
		return slot <= 0 ? null : vals[slot - 1];
	}

	public function set(index:Int64, value:T):Void {
		var page = index >> PAGE_SHIFT;
		if (count == 0) {
			pages.resize(0);
			basePage = page;
		}
		if (Int64.compare(page, basePage) < 0) {
			var pad = Int64.toInt(Int64.sub(basePage, page));
			var oldLen = pages.length;
			pages.resize(oldLen + pad);
			var i = oldLen - 1;
			while (i >= 0) {
				pages[i + pad] = pages[i];
				--i;
			}
			var k = 0;
			while (k < pad) {
				pages[k] = null;
				++k;
			}
			basePage = page;
		}
		var rel = relativePage(index);
		if (rel >= pages.length)
			pages.resize(rel + 1);
		var p = pages[rel];
		if (p == null) {
			p = [];
			pages[rel] = p;
		}
		var off = index.low & PAGE_MASK;
		while (p.length <= off)
			p.push(0);
		var existing = p[off];
		if (existing > 0) {
			vals[existing - 1] = value;
			return;
		}
		var slot = count++;
		if (slot < vals.length) {
			vals[slot] = value;
			keyHi[slot] = index.high;
			keyLo[slot] = index.low;
		} else {
			vals.push(value);
			keyHi.push(index.high);
			keyLo.push(index.low);
		}
		p[off] = slot + 1;
	}

	public function remove(index:Int64):Null<T> {
		var rel = relativePage(index);
		if (rel < 0 || rel >= pages.length)
			return null;
		var p = pages[rel];
		var off = index.low & PAGE_MASK;
		if (p == null || off >= p.length)
			return null;
		var slot = p[off];
		if (slot <= 0)
			return null;
		p[off] = 0;
		var removed = vals[slot - 1];
		swapRemoveFrom(slot - 1);
		return removed;
	}

	inline function swapRemoveFrom(slot:Int):Void {
		var last = --count;
		if (slot != last) {
			var lh = keyHi[last];
			var ll = keyLo[last];
			vals[slot] = vals[last];
			keyHi[slot] = lh;
			keyLo[slot] = ll;
			var rel = relativePage(Int64.make(lh, ll));
			if (rel >= 0 && rel < pages.length) {
				var lp = pages[rel];
				if (lp != null) {
					var off = ll & PAGE_MASK;
					if (off < lp.length)
						lp[off] = slot + 1;
				}
			}
		}
		vals[last] = null;
		keyHi[last] = 0;
		keyLo[last] = 0;
	}

	static inline function compareKey(aHi:Int, aLo:Int, bHi:Int, bLo:Int):Int {
		if (aHi != bHi)
			return aHi < bHi ? -1 : 1;
		if (aLo == bLo)
			return 0;
		var an = aLo < 0;
		var bn = bLo < 0;
		if (an != bn)
			return an ? 1 : -1;
		return aLo < bLo ? -1 : 1;
	}

	public function extractRange(lo:Int64, hi:Int64, out:Array<T>):Void {
		if (Int64.compare(lo, hi) >= 0 || count == 0)
			return;
		var lhi = lo.high, llo = lo.low;
		var hhi = hi.high, hlo = hi.low;
		var i = count - 1;
		while (i >= 0) {
			var kh = keyHi[i];
			var kl = keyLo[i];
			if (compareKey(kh, kl, lhi, llo) >= 0 && compareKey(kh, kl, hhi, hlo) < 0) {
				var v = vals[i];
				var rel = relativePage(Int64.make(kh, kl));
				if (rel >= 0 && rel < pages.length) {
					var p = pages[rel];
					if (p != null) {
						var off = kl & PAGE_MASK;
						if (off < p.length)
							p[off] = 0;
					}
				}
				out.push(v);
				swapRemoveFrom(i);
			}
			--i;
		}
		trimPages();
	}

	function trimPages():Void {
		while (pages.length > 0 && isEmptyPage(pages[0])) {
			pages.shift();
			basePage = Int64.add(basePage, 1);
		}
		while (pages.length > 0 && isEmptyPage(pages[pages.length - 1]))
			pages.pop();
	}

	static function isEmptyPage(p:Array<Int>):Bool {
		if (p == null)
			return true;
		for (v in p)
			if (v > 0)
				return false;
		return true;
	}

	public function extractAll(out:Array<T>):Void {
		var i = 0;
		while (i < count) {
			out.push(vals[i]);
			vals[i] = null;
			++i;
		}
		count = 0;
		vals.resize(0);
		keyHi.resize(0);
		keyLo.resize(0);
		pages = [];
		basePage = Int64.ofInt(0);
	}
}
