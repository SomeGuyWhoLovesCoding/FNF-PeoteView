// Part of the chart extern (class ChartFileReader in chart_file_core.cpp).
// Included inside the class body; do not include this file directly.
//
// editor-contents.h — the editor's bulk staging and note commands on chart
// contents: add, replace, mirror, shift, hold duration and retype.

	// ================================================================
	// Bulk edit API (v3.5) — stage, then commit ONE call.
	//
	// The editor's batch gestures (paste, delete-selection, undo/redo of
	// either) used to cross the FFI per note: one addNote()/removeNote()
	// call each, every one paying lock + lookup + index-shift. The bulk API
	// collapses a whole batch into a single commit while keeping the store
	// semantics byte-identical (each note still goes through the same
	// add()/remove() paths — under ONE lock instead of one per note).
	//
	// addNotes() also computes THE EXACT FINAL GLOBAL INDEXES of the newly
	// added notes, compressed into inclusive ranges in the persistent
	// added-range block below — the 100%-correct undo input. The ids a
	// per-note add() returns go stale the moment a later add lands at or
	// below them, so they are NOT used; see the proof comment in addNotes().
	// ================================================================

	// Staging buffers (editor-thread only — the commits take the lock).
	struct StagedNote {
		double position;    // seconds
		double duration;    // milliseconds
		uint32_t index, type, lane;
	};
	std::vector<StagedNote> stagedNotes;
	struct StagedRange { int64_t lo, hi; };
	std::vector<StagedRange> stagedRanges;

	// The added-range result block: pairs of [lo, hi] global indexes,
	// sorted ascending, merged-touching — read back through
	// getAddedRangeCount()/getAddedRangeLo()/getAddedRangeHi() with zero
	// allocation (the same persistent-block pattern as rangeBlock).
	std::vector<int64_t> addedRanges; // flattened [lo0, hi0, lo1, hi1, ...]
	int32_t addedRangeCount = 0;

	void stageNote(double position, double duration, uint32_t index,
	    uint32_t type, uint32_t lane) {
		StagedNote sn;
		sn.position = position;
		sn.duration = duration;
		sn.index = index;
		sn.type = type;
		sn.lane = lane;
		stagedNotes.push_back(sn);
	}

	void stageRemovalRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedRanges.push_back(sr);
	}

	// === Mirror staging (v3.7) ===
	// The selection's id ranges, staged for the in-place column flip.
	// Kept SEPARATE from stagedRanges: a gesture stages either a removal
	// or a mirror, never both, and the mirror's commit semantics differ
	// (involution — no normalization needed, see mirrorNotes).
	std::vector<StagedRange> stagedMirrorRanges;

	void clearStaged() {
		stagedNotes.clear();
		stagedRanges.clear();
		stagedMirrorRanges.clear();
		stagedShiftRanges.clear();
		stagedClipRanges.clear();
	}

	// Stages one inclusive [lo..hi] id range for the mirror commit.
	void stageMirrorRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedMirrorRanges.push_back(sr);
	}

	// === Shift staging (v3.8) ===
	// The selection's id ranges, staged for the in-place column/lane
	// move. Kept separate from the mirror ranges (same reasoning): a
	// gesture stages exactly one kind.
	std::vector<StagedRange> stagedShiftRanges;

	// Stages one inclusive [lo..hi] id range for the shift commit.
	void stageShiftRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedShiftRanges.push_back(sr);
	}

	// Appends one [lo, hi] pair to the added-range block, merging it with
	// the tail when it touches or overlaps (callers emit in ascending id
	// order, so the merge only ever looks at the last entry).
	void pushAddedRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		if (addedRangeCount > 0) {
			const int64_t lastHi = addedRanges[(size_t)(2 * (addedRangeCount - 1) + 1)];
			if (lo <= lastHi + 1) { // touching or overlapping — fuse
				if (hi > lastHi)
					addedRanges[(size_t)(2 * (addedRangeCount - 1) + 1)] = hi;
				return;
			}
		}
		addedRanges.push_back(lo);
		addedRanges.push_back(hi);
		++addedRangeCount;
	}

	// === v3.8: THE TWO-THREAD BULK ADD (plan / commit / fixup) ===
	// === THE EXACT-INDEX PROOF (why the group ranges are final) ===
	// The staged batch is sorted ascending by position and inserted in
	// that order. Consider one equal-position group of m notes (ties
	// keep staging order). The FIRST member lands at the store's
	// lower-bound slot r for that position. Every LATER member of the
	// group has the SAME position, so its lower bound is that same slot
	// r (the previously inserted group members sit there): each lands
	// at r and pushes the earlier members up by one. After all m
	// inserts the group occupies EXACTLY [r .. r+m-1]. Notes with a
	// strictly greater position always insert after the group (never
	// shifting it), and notes with a strictly smaller position insert
	// below it — so the range is final once the group is done. Groups
	// emit ascending, disjoint, possibly touching ranges —
	// pushAddedRange coalesces those into the minimal range array.
	//
	// The exact-index proof is position-local: an equal-position group
	// of m notes, inserted as a contiguous in-order run at the store's
	// lower-bound slot r for that position, ends up occupying exactly
	// [r .. r+m-1]. The dual path therefore PLANS first (sequential,
	// under the lock, no tree writes): each group's shard and its r are
	// computed from the batch + live trees alone — r from ONE
	// lower-bound search, adjusted by the pending inserts already
	// planned into that shard (all of them sit at or below this group's
	// position by the ascending walk, so the arithmetic is exact).
	// COMMIT then writes groups on TWO THREADS (chart_dual_run) split
	// by parity — but ONLY when no shard receives groups from BOTH
	// halves (a shared shard would take interleaved writes; the check
	// is a sorted-intersection of the two halves' shard sets). Each
	// thread's writes are tree-only (insertPlanned) on shards no other
	// thread touches: zero shared state. FIXUP (after the join) does
	// the shared accounting once: rebuildTotals + one LRU touch per
	// written shard. New-shard creation (an insert beyond the current
	// range) can't be planned safely — the batch falls back to the
	// sequential store.add() loop, identical semantics, one thread.
	// The added-range block is emitted from the PLANNED ids (the
	// group's final id = shard baseId + r, final and unshiftable by
	// the proof), so undo stays 100% index-exact on either path.
	int64_t addNotes() {
		addedRangeCount = 0;
		addedRanges.clear(); // persistent capacity stays; contents reset
		if (stagedNotes.empty()) {
			return 0;
		}
		std::stable_sort(stagedNotes.begin(), stagedNotes.end(),
		    [](const StagedNote& a, const StagedNote& b) { return a.position < b.position; });
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		dirty = true;
		struct Group { size_t begin, count; double position; };
		std::vector<Group> groups;
		{
			size_t i = 0;
			while (i < stagedNotes.size()) {
				size_t j = i + 1;
				while (j < stagedNotes.size()
				    && stagedNotes[j].position == stagedNotes[i].position) ++j;
				Group g;
				g.begin = i; g.count = j - i; g.position = stagedNotes[i].position;
				groups.push_back(g);
				i = j;
			}
		}
		// --- PLAN (sequential, exact; may bail to the fallback) ---
		struct Plan { size_t groupIndex, shard, slot; };
		std::vector<Plan> plan;
		plan.reserve(groups.size());
		std::vector<size_t> pendingInShard;
		bool fallback = false;
		for (size_t gi = 0; gi < groups.size() && !fallback; ++gi) {
			const Group& g = groups[gi];
			const size_t ui = store.routeOf(g.position);
			if (ui == store.shardCount()) { fallback = true; break; }
			store.shardLowerBound(ui, g.position); // ensureOpen side effect
			if (pendingInShard.size() <= ui) pendingInShard.resize(ui + 1, 0);
			// r = the tree's lower bound (which already reflects every
			// LATER position below g's) + the pending inserts planned
			// into this shard (positions <= g.position by construction).
			const size_t r = store.shardLowerBound(ui, g.position) + pendingInShard[ui];
			Plan p;
			p.groupIndex = gi;
			p.shard = ui;
			p.slot = r;
			plan.push_back(p);
			pendingInShard[ui] += g.count;
		}
		if (fallback) {
			// The sequential path (new shard creation / any unplannable
			// batch): the original store.add() loop.
			size_t i = 0;
			int64_t added = 0;
			while (i < stagedNotes.size()) {
				size_t j = i + 1;
				while (j < stagedNotes.size()
				    && stagedNotes[j].position == stagedNotes[i].position) ++j;
				const size_t m = j - i;
				int64_t firstId = -1;
				for (size_t k = i; k < j; ++k) {
					const StagedNote& sn = stagedNotes[k];
					const int64_t id = store.add(packNote(sn.position, sn.duration,
					    sn.index, sn.type, sn.lane));
					if (k == i) firstId = id;
					++added;
				}
				if (firstId >= 0)
					pushAddedRange(firstId, firstId + (int64_t)m - 1);
				i = j;
			}
			stagedNotes.clear();
			return (int64_t)addedRangesTotal();
		}
		// --- COMMIT (two threads when provably safe) ---
		// Split the plan by parity; each half is ascending and writes
		// only its shards' trees. Safe iff the halves' shard sets are
		// disjoint (a shared shard would interleave tree writes).
		bool shardShared = false;
		{
			std::vector<size_t> evenShards, oddShards;
			for (const Plan& p : plan)
				(p.groupIndex % 2 ? oddShards : evenShards).push_back(p.shard);
			std::sort(evenShards.begin(), evenShards.end());
			std::sort(oddShards.begin(), oddShards.end());
			size_t a = 0, b = 0;
			while (a < evenShards.size() && b < oddShards.size()) {
				if (evenShards[a] == oddShards[b]) { shardShared = true; break; }
				if (evenShards[a] < oddShards[b]) ++a; else ++b;
			}
		}
		auto commitHalf = [&](const std::vector<size_t>& idxs) {
			for (size_t which : idxs) {
				const Plan& p = plan[which];
				const Group& g = groups[p.groupIndex];
				// The group's members, packed, in staging order — the
				// contiguous-run requirement of the proof.
				std::vector<ChartNote> cns;
				cns.reserve(g.count);
				for (size_t k = g.begin; k < g.begin + g.count; ++k) {
					const StagedNote& sn = stagedNotes[k];
					cns.push_back(packNote(sn.position, sn.duration, sn.index, sn.type, sn.lane));
				}
				store.insertPlanned(p.shard, p.slot, cns.data(), g.count);
			}
		};
		if (!shardShared && plan.size() >= 2) {
			std::vector<size_t> evenIdx, oddIdx;
			for (size_t pi = 0; pi < plan.size(); ++pi)
				(plan[pi].groupIndex % 2 ? oddIdx : evenIdx).push_back(pi);
			chart_dual_run([&] { commitHalf(evenIdx); }, [&] { commitHalf(oddIdx); });
		}
		else {
			std::vector<size_t> allIdx(plan.size());
			for (size_t pi = 0; pi < plan.size(); ++pi) allIdx[pi] = pi;
			commitHalf(allIdx);
		}
		// --- FIXUP (sequential, once): accounting + LRU. The planned
		// ids are final (the proof), so emit the added-range block now.
		std::vector<size_t> writtenShards;
		for (const Plan& p : plan)
			writtenShards.push_back(p.shard);
		std::sort(writtenShards.begin(), writtenShards.end());
		writtenShards.erase(std::unique(writtenShards.begin(), writtenShards.end()), writtenShards.end());
		store.rebuildAccounting(writtenShards);
		for (const Plan& p : plan) {
			const Group& g = groups[p.groupIndex];
			const int64_t firstId = store.shardBaseId(p.shard) + (int64_t)p.slot;
			pushAddedRange(firstId, firstId + (int64_t)g.count - 1);
		}
		stagedNotes.clear();
		return (int64_t)addedRangesTotal();
	}

	// Sum of the added-range block's widths — the note count it represents.
	int64_t addedRangesTotal() const {
		int64_t n = 0;
		for (int32_t k = 0; k < addedRangeCount; ++k)
			n += addedRanges[(size_t)(2 * k + 1)] - addedRanges[(size_t)(2 * k)] + 1;
		return n;
	}

	// === Mirror commit (v3.7) — see chart_file.h for the contract ===
	// Rewrites the column index of every note in the staged mirror
	// ranges IN PLACE: index := indexLo + indexHi - index. An
	// involution per note — running the commit twice restores every
	// original column — so undo/redo literally replay this call on the
	// same ranges. No add/remove happens: the store orders notes by
	// position only, so ids stay put and the selection (a set of ids)
	// needs no remap. Ranges are only clamped to the live store size;
	// they are deliberately NOT normalized (an id staged twice flips
	// twice = lands back on its original column — harmless), and the
	// walk order does not matter for the same reason. Returns the number
	// of notes flipped.
	int64_t mirrorNotes(int32_t indexLo, int32_t indexHi) {
		if (stagedMirrorRanges.empty()) return 0;
		// Mirror over the full 32-bit column field: idx := lo + hi - idx
		// (unsigned wrap). The staged ranges stay as-is (an id staged twice
		// flips twice = lands back on its original column).
		uint32_t lo = (uint32_t)indexLo, hi = (uint32_t)indexHi;
		if (hi < lo) { const uint32_t t = lo; lo = hi; hi = t; }
		const uint32_t sum = lo + hi;
		std::vector<StagedRange> ranges;
		ranges.swap(stagedMirrorRanges);
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		int64_t flipped = 0;
		for (const StagedRange& sr : ranges)
			flipped += store.mirrorIndexRange(sr.lo, sr.hi, sum);
		if (flipped > 0) dirty = true;
		return flipped;
	}

	// === Shift commit (v3.8) — the Alt+arrow column/lane move ===
	// Rewrites every note in the staged shift ranges IN PLACE: column
	// := wrapMod(column + dIndex, mania), lane := wrapMod(lane + dLane,
	// strumlineCount) — the EXACT wrap discipline the v3.7.1 paste
	// lands notes with (non-negative modulo; Haxe's % keeps the
	// dividend's sign, so C++ % here needs the same guard — both
	// operands arrive non-negative from the editor, but the wrap is
	// written explicitly anyway). Positions, durations, types are
	// untouched and no note is added or removed: ids never move, so
	// the selection survives untouched and UNDO/REDO replay the
	// mirrored delta (-dIndex, -dLane) on the same ranges — a shift by
	// its own inverse. Returns the number of notes shifted.
	int64_t shiftNotes(int32_t dIndex, int32_t dLane, int32_t mania,
	    int32_t strumlineCount) {
		if (stagedShiftRanges.empty()) return 0;
		if (mania < 1) mania = 1;
		if (strumlineCount < 1) strumlineCount = 1;
		std::vector<StagedRange> ranges;
		ranges.swap(stagedShiftRanges);
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		int64_t shifted = 0;
		for (const StagedRange& sr : ranges)
			shifted += store.shiftRange(sr.lo, sr.hi, dIndex, dLane,
				(uint32_t)mania, (uint32_t)strumlineCount);
		if (shifted > 0) dirty = true;
		return shifted;
	}

	struct EdNote {
		double pos = 0.0;   // seconds
		double dur = 0.0;   // milliseconds
		int64_t idx = 0;    // stored 32-bit column (unsigned bits)
		int64_t type = 0;   // stored 24-bit type
		int64_t lane = 0;   // stored 8-bit strumline
		bool operator==(const EdNote& o) const {
			return pos == o.pos && dur == o.dur && idx == o.idx && type == o.type && lane == o.lane;
		}
	};

	// Field-keyed note lookup (the replace undo/redo path): first note with
	// exactly these fields, using the native position-sorted store.
	int64_t edFindNoteByFields(double position, double duration, int32_t index, int32_t type, int32_t lane) {
		EdNote d;
		d.pos = position;
		d.dur = duration;
		d.idx = (int64_t)(uint32_t)index;
		d.type = (int64_t)(uint32_t)type & 0xFFFFFF;
		d.lane = (int64_t)(uint32_t)lane & 0xFF;
		return edFindNoteByData(d);
	}

	// ---- note field helpers ----
	bool edReadNote(int64_t id, EdNote& out) {
		double p = 0.0, d = 0.0;
		uint64_t k = 0;
		if (!getNoteFields(id, p, d, k)) return false;
		out.pos = p;
		out.dur = d;
		out.idx = (int64_t)(k >> 32);
		out.type = (int64_t)((k >> 8) & 0xFFFFFFu);
		out.lane = (int64_t)(k & 0xFFu);
		return true;
	}

	bool edNoteMatches(int64_t id, const EdNote& d) {
		EdNote n;
		if (id < 0 || id >= (int64_t)store.size()) return false;
		if (!edReadNote(id, n)) return false;
		return n == d;
	}

	std::vector<EdRange> edReadAddedRanges() const {
		std::vector<EdRange> out;
		for (int32_t k = 0; k < addedRangeCount; ++k) {
			const int64_t lo = addedRanges[(size_t)(2 * k)];
			const int64_t hi = addedRanges[(size_t)(2 * k + 1)];
			if (lo >= 0 && hi >= lo) {
				EdRange r; r.lo = lo; r.hi = hi;
				out.push_back(r);
			}
		}
		return out;
	}

	// ---- bulk primitives (selection remap included) ----
	std::vector<EdRange> edBulkAdd(const std::vector<EdNote>& datas) {
		std::vector<EdRange> out;
		if (datas.empty()) return out;
		clearStaged();
		for (const EdNote& d : datas)
			stageNote(d.pos, d.dur, (uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane);
		if (addNotes() <= 0) return out;
		return edReadAddedRanges();
	}

	int64_t edSilentAdd(const EdNote& d) {
		const int64_t id = addNote(d.pos, d.dur, (uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane);
		if (id >= 0) edRemapForInsert(id);
		return id;
	}

	int64_t edSilentInsertAt(int64_t id, const EdNote& d) {
		const int64_t got = insertNoteAtId(id, d.pos, d.dur, (uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane);
		if (got >= 0) edRemapForInsert(got);
		return got;
	}

	void edSilentRemove(int64_t id) {
		if (id < 0 || id >= (int64_t)store.size()) return;
		removeNote(id);
		edRemapForRemove(id);
	}

	// Unrecorded replace at one id: replaces in place through the store's
	// position-sorted replace (same id when the position is unchanged, the
	// sorted slot otherwise) and remaps the selection with the move. Used by
	// edReplace and by the kind-2 undo/redo replay so the store order stays
	// exact either way.
	int64_t edSilentReplace(int64_t oldId, const EdNote& d) {
		const bool wasSelected = edIsSelected(oldId);
		const int64_t newId = replaceNoteAtId(oldId, d.pos, d.dur,
			(uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane);
		if (newId < 0) return -1;
		if (newId != oldId) {
			edRemapForRemove(oldId);
			edRemapForInsert(newId);
			if (wasSelected && !edIsSelected(newId)) edInsertId(newId);
		} else if (wasSelected && !edIsSelected(newId)) {
			edInsertId(newId);
		}
		return newId;
	}

	int64_t edMirrorCommit(const std::vector<EdRange>& ranges, uint32_t indexLo, uint32_t indexHi) {
		if (ranges.empty()) return 0;
		clearStaged();
		for (const EdRange& r : ranges) stageMirrorRange(r.lo, r.hi);
		return mirrorNotes((int32_t)indexLo, (int32_t)indexHi);
	}

	int64_t edShiftCommit(const std::vector<EdRange>& ranges, int32_t dIndex, int32_t dLane,
			int32_t mania, int32_t strumlineCount) {
		if (ranges.empty()) return 0;
		clearStaged();
		for (const EdRange& r : ranges) stageShiftRange(r.lo, r.hi);
		return shiftNotes(dIndex, dLane, mania, strumlineCount);
	}

	int64_t edFindNoteByData(const EdNote& d) {
		const int64_t len = (int64_t)store.size();
		if (len <= 0) return -1;
		int64_t i = store.lowerBoundPos(d.pos);
		for (; i < len; ++i) {
			EdNote n;
			if (!edReadNote(i, n)) break;
			if (n.pos != d.pos) break;
			if (n == d) return i;
		}
		return -1;
	}

	// ---- recorded editor commands ----
	int64_t edAdd(double position, double duration, int32_t index, int32_t type, int32_t lane) {
		EdNote d;
		d.pos = position; d.dur = duration;
		d.idx = (int64_t)(uint32_t)index; d.type = (int64_t)(uint32_t)type & 0xFFFFFF; d.lane = (int64_t)(uint32_t)lane & 0xFF;
		std::vector<EdNote> one; one.push_back(d);
		const std::vector<EdRange> ranges = edBulkAdd(one);
		if (ranges.empty()) return -1;
		edRemapForInsertSpan(ranges);
		EdCmd cmd;
		cmd.kind = 0;
		EdNote after;
		if (edReadNote(ranges[0].lo, after)) cmd.afters.push_back(after);
		cmd.addedRanges = ranges;
		cmd.ids.push_back(ranges[0].lo);
		edPushCmd(std::move(cmd));
		return ranges[0].lo;
	}

	int64_t edReplace(int64_t oldId, double position, double duration, int32_t index, int32_t type, int32_t lane) {
		if (oldId < 0 || oldId >= (int64_t)store.size()) return -1;
		EdNote before;
		if (!edReadNote(oldId, before)) return -1;
		EdNote wanted;
		wanted.pos = position;
		wanted.dur = duration;
		wanted.idx = (int64_t)(uint32_t)index;
		wanted.type = (int64_t)(uint32_t)type & 0xFFFFFF;
		wanted.lane = (int64_t)(uint32_t)lane & 0xFF;
		const int64_t newId = edSilentReplace(oldId, wanted);
		if (newId < 0) return -1;
		EdNote after;
		if (!edReadNote(newId, after)) return -1;
		EdCmd cmd;
		cmd.kind = 2;
		cmd.befores.push_back(before);
		cmd.afters.push_back(after);
		cmd.ids.push_back(oldId);   // ids[0] = id before the replace
		cmd.ids.push_back(newId);   // ids[1] = id after the replace
		edPushCmd(std::move(cmd));
		return newId;
	}

	bool edMirrorSelection() {
		if (edSelection.empty()) return false;
		// Mirror axis = the min/max 32-bit column over the SELECTED notes.
		// Scans the selected id ranges through the store's contiguous range
		// walk (no per-note binary search; full 32-bit column values).
		uint32_t indexLo = 0xFFFFFFFFu, indexHi = 0u;
		int64_t seen = 0;
		const int64_t len = (int64_t)store.size();
		{
			std::shared_lock<std::shared_mutex> lk(dataMutex);
			for (const EdRange& r : edSelection) {
				const int64_t lo = r.lo < 0 ? 0 : r.lo;
				const int64_t hi = r.hi >= len ? len - 1 : r.hi;
				if (lo > hi) continue;
				uint32_t mn = 0xFFFFFFFFu, mx = 0u;
				const int64_t hit = store.indexBoundsRange(lo, hi, mn, mx);
				if (hit <= 0) continue;
				seen += hit;
				if (mn < indexLo) indexLo = mn;
				if (mx > indexHi) indexHi = mx;
			}
		}
		if (seen <= 0 || indexLo > indexHi) return false;
		const int64_t flipped = edMirrorCommit(edSelection, indexLo, indexHi);
		if (flipped <= 0) return false;
		EdCmd cmd;
		cmd.kind = 3;
		EdNote axis;
		axis.idx = (int64_t)indexLo;
		axis.lane = (int64_t)indexHi;
		cmd.befores.push_back(axis);
		cmd.addedRanges = edSelection;
		edPushCmd(std::move(cmd));
		return true;
	}

	bool edShiftSelection(int32_t dIndex, int32_t dLane, int32_t mania, int32_t strumlineCount) {
		if (edSelection.empty()) return false;
		if (dIndex == 0 && dLane == 0) return false;
		if (mania < 1) mania = 1;
		if (strumlineCount < 1) strumlineCount = 1;
		if (strumlineCount > 256) strumlineCount = 256; // 8-bit lane field
		// Record the deltas canonicalized into [0, range) so the stored
		// command can never hold a delta whose negation overflows (INT32_MIN)
		// and undo/redo replay the exact same modular move (undo = +inverse).
		const uint32_t normIndex = (uint32_t)((((int64_t)dIndex % mania) + mania) % mania);
		const uint32_t normLane = (uint32_t)((((int64_t)dLane % strumlineCount) + strumlineCount) % strumlineCount);
		// A delta that lands on the same index and lane changes nothing:
		// report it as a no-op and push no history entry.
		if (normIndex == 0u && normLane == 0u) return false;
		const int64_t shifted = edShiftCommit(edSelection, (int32_t)normIndex, (int32_t)normLane, mania, strumlineCount);
		if (shifted <= 0) return false;
		EdCmd cmd;
		cmd.kind = 4;
		EdNote d;
		d.dur = (double)normIndex;
		d.idx = (int64_t)normLane;
		d.type = (int64_t)mania;
		d.lane = (int64_t)strumlineCount;
		cmd.befores.push_back(d);
		cmd.addedRanges = edSelection;
		edPushCmd(std::move(cmd));
		return true;
	}

	// Hold-duration note tool: clamp the ms duration, and when it changes the
	// note, replace it at the SAME id as one recorded undo entry.
	int64_t edSetHoldDurationMs(int64_t id, double durMs, double stepMs) {
		if (stepMs > 0.0) durMs = std::floor(durMs / stepMs + 0.5) * stepMs;
		if (!(durMs > 0.0)) durMs = 0.0;
		if (durMs > 16777215.0) durMs = 16777215.0;
		EdNote old;
		if (!edReadNote(id, old)) return -1;
		const double newDur = durMs;
		if (newDur == old.dur) return id;
		return edReplace(id, old.pos, newDur, (int32_t)(uint32_t)old.idx,
			(int32_t)(uint32_t)old.type, (int32_t)(uint32_t)old.lane);
	}

	// Retype note tool: change only the note type at the SAME id as one
	// recorded undo entry. Returns the (same) id, or -1 on a bad id.
	int64_t edRetypeHeld(int64_t id, int32_t penType) {
		EdNote old;
		if (!edReadNote(id, old)) return -1;
		if ((int32_t)(uint32_t)old.type == penType) return id;
		return edReplace(id, old.pos, old.dur, (int32_t)(uint32_t)old.idx, penType,
			(int32_t)(uint32_t)old.lane);
	}

	int32_t getAddedRangeCount() const { return addedRangeCount; }
	int64_t getAddedRangeLo(int32_t at) const {
		if (at < 0 || at >= addedRangeCount) return -1;
		return addedRanges[(size_t)(2 * at)];
	}
	int64_t getAddedRangeHi(int32_t at) const {
		if (at < 0 || at >= addedRangeCount) return -1;
		return addedRanges[(size_t)(2 * at + 1)];
	}
