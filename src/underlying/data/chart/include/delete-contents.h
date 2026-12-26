// Part of the chart extern (class ChartFileReader in chart_file_core.cpp).
// Included inside the class body; do not include this file directly.
//
// delete-contents.h — deletes chart contents: single-note and staged-range
// removal, plus the native removal undo snapshot.

	void removeNote(int64_t id) {
		if (id < 0 || id >= store.size()) return;
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		store.remove(id);
		dirty = true;
	}

	// v3.8: the per-shard AFTERWORK of a bulk removal — dense per-shard
	// rebuilds on TWO THREADS via the store's postRemoveShards (disjoint
	// shard state = race-free halves). The reader's pass stays thin: the
	// id walk collects touched shards, then hands them over.

	// Commits EVERY staged removal range as one removal. The ranges are
	// normalized first (sorted, overlapping/touching merged, clamped to the
	// store bounds) so double-staging an id can never remove it twice;
	// the pass then walks the ranges DESCENDING (highest id first), which
	// keeps every not-yet-removed lower id valid — the same discipline the
	// Haxe-side batch removal used, minus the per-note FFI boundary.
	// Returns the number of notes removed.
	int64_t removeNotesFromRangeArray() {
		if (stagedRanges.empty()) return 0;
		// Normalize: sort by lo, then merge touching/overlapping.
		std::sort(stagedRanges.begin(), stagedRanges.end(),
		    [](const StagedRange& a, const StagedRange& b) { return a.lo < b.lo; });
		std::vector<StagedRange> merged;
		for (const StagedRange& sr : stagedRanges) {
			if (!merged.empty() && sr.lo <= merged.back().hi + 1) {
				if (sr.hi > merged.back().hi) merged.back().hi = sr.hi;
			}
			else {
				merged.push_back(sr);
			}
		}
		stagedRanges.clear();
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		int64_t removed = 0;
		// v3.8: the id walk stays SEQUENTIAL (ids shift as notes leave;
		// exactness demands it). The per-shard afterwork (flat-cache
		// re-materialization) runs afterwards on TWO THREADS: a shard
		// that the walk EMPTIED is erased from the units vector, so
		// indexes collected DURING the walk would dangle — the safe set
		// is the store's CURRENT open shards (any shard the walk touched
		// is either still open now or was erased; unopened shards have
		// no cache at all).
		for (auto it = merged.rbegin(); it != merged.rend(); ++it) {
			int64_t hi = it->hi;
			int64_t lo = it->lo;
			// Clamps read the LIVE store size: an earlier (higher) range's
			// removals shrank the store, so a later range's clamps must not
			// use a snapshot. Ranges walk DESCENDING, so lower ranges stay
			// valid while the higher ones disappear.
			if (hi >= (int64_t)store.size()) hi = (int64_t)store.size() - 1;
			if (lo < 0) lo = 0;
			for (int64_t id = hi; id >= lo; --id) {
				if (id >= (int64_t)store.size() || id < 0) continue;
				store.remove(id);
				++removed;
			}
			if (store.size() <= 0) break;
		}
		if (removed > 0) {
			dirty = true;
			store.postRemoveOpenShards();
		}
		return (int64_t)removed;
	}

	// === Native removal undo snapshot (v4.5) ===
	// A delete/cut used to capture one EditNoteData per removed note on
	// the Haxe side — a select-all delete on the 2.35M chart allocated
	// 2.35M objects and the GC scanned them all. The snapshot now lives
	// here as a compact native array: capture reads the staged removal
	// ranges once (before the removal), replay re-adds them with ONE
	// addNotes commit, and the Haxe command keeps only an int id.
	//
	// UndoNote is 24 bytes (kind packed), vs ~48 B per Haxe object.
	struct UndoNote {
		int64_t id;        // the id the note held BEFORE the removal
		double position;   // seconds, ABSOLUTE (the clipboard is relative)
		double duration;   // seconds
		uint64_t kind;     // (idx:32 << 32) | (type:24 << 8) | lane:8
	};
	std::unordered_map<int32_t, std::vector<UndoNote>> removalSnapshots;
	int32_t nextRemovalSnapshotId = 1;

	// Snapshot every note in the CURRENT staged removal ranges. The
	// ranges are normalized exactly like removeNotesFromRangeArray, but
	// NOT consumed — the removal that follows clears them. Returns -1
	// when nothing is staged or the ranges are empty.
	int32_t captureRemovalSnapshot() {
		if (stagedRanges.empty()) return -1;
		std::sort(stagedRanges.begin(), stagedRanges.end(),
		    [](const StagedRange& a, const StagedRange& b) { return a.lo < b.lo; });
		std::vector<StagedRange> merged;
		for (const StagedRange& sr : stagedRanges) {
			if (!merged.empty() && sr.lo <= merged.back().hi + 1) {
				if (sr.hi > merged.back().hi) merged.back().hi = sr.hi;
			} else {
				merged.push_back(sr);
			}
		}
		std::vector<UndoNote> snap;
		{
			std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
			const int64_t len = (int64_t)store.size();
			for (const StagedRange& r : merged) {
				int64_t lo = r.lo < 0 ? 0 : r.lo;
				int64_t hi = r.hi >= len ? len - 1 : r.hi;
				for (int64_t i = lo; i <= hi; ++i) {
					double p = 0.0, d = 0.0;
					uint64_t k = 0;
					if (!store.getNoteFields(i, p, d, k)) continue;
					UndoNote un;
					un.id = i;
					un.position = p;
					un.duration = d;
					un.kind = k;
					snap.push_back(un);
				}
			}
		}
		if (snap.empty()) return -1;
		const int32_t id = nextRemovalSnapshotId++;
		removalSnapshots[id] = std::move(snap);
		return id;
	}

	void dropRemovalSnapshot(int32_t id) {
		removalSnapshots.erase(id);
	}

	// Re-adds a captured snapshot at the EXACT ids the notes were removed
	// from, ascending. Every surviving note keeps its id, so the id ranges
	// older history entries recorded stay valid. The old position-insert
	// form appended the restored notes AFTER the ties at their position,
	// which shifted ids and made later undo/redo touch the wrong notes.
	// Fills the added-range block. Returns the number re-added.
	int64_t replayRemovalSnapshot(int32_t id) {
		auto it = removalSnapshots.find(id);
		if (it == removalSnapshots.end() || it->second.empty()) return 0;
		const std::vector<UndoNote>& snap = it->second;
		addedRangeCount = 0;
		addedRanges.clear();
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		int64_t reAdded = 0;
		for (const UndoNote& un : snap) {
			const ChartNote cn = packNote(un.position, un.duration,
				(uint32_t)(un.kind >> 32), (uint32_t)((un.kind >> 8) & 0xFFFFFFu),
				(uint32_t)(un.kind & 0xFFu));
			const int64_t at = store.insertAtId(un.id, cn);
			pushAddedRange(at, at);
			++reAdded;
		}
		if (reAdded > 0) dirty = true;
		return reAdded;
	}
