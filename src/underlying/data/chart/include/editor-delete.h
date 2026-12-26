// Part of the chart extern (class ChartFileReader in chart_file_core.cpp).
// Included inside the class body; do not include this file directly.
//
// editor-delete.h — the editor's recorded delete commands: remove by id,
// remove-by-ids, delete-selection and remove-staged-ranges.

	int64_t edBulkRemoveRanges(const std::vector<EdRange>& ranges, bool captureUndo) {
		if (ranges.empty()) return 0;
		const int64_t len = (int64_t)store.size();
		std::vector<EdRange> spans;
		for (const EdRange& r : ranges) {
			const int64_t lo = r.lo < 0 ? 0 : r.lo;
			const int64_t hi = r.hi >= len ? len - 1 : r.hi;
			if (lo <= hi) {
				EdRange s; s.lo = lo; s.hi = hi;
				spans.push_back(s);
			}
		}
		if (spans.empty()) return 0;
		clearStaged();
		for (const EdRange& r : spans) stageRemovalRange(r.lo, r.hi);
		const int32_t snapshotId = captureUndo ? captureRemovalSnapshot() : -1;
		const int64_t removed = removeNotesFromRangeArray();
		if (captureUndo) {
			if (removed > 0) {
				edLastRemoveSnapshotId = snapshotId;
			} else {
				if (snapshotId >= 0) dropRemovalSnapshot(snapshotId);
				edLastRemoveSnapshotId = -1;
			}
		}
		std::sort(spans.begin(), spans.end(), [](const EdRange& a, const EdRange& b) {
			if (a.lo != b.lo) return a.lo > b.lo;
			return a.hi > b.hi;
		});
		for (const EdRange& r : spans) edRemapForRemoveSpan(r.lo, r.hi);
		return removed;
	}

	bool edRemove(int64_t id) {
		if (id < 0 || id >= (int64_t)store.size()) return false;
		EdNote data;
		if (!edReadNote(id, data)) return false;
		EdRange r; r.lo = id; r.hi = id;
		std::vector<EdRange> one; one.push_back(r);
		edBulkRemoveRanges(one, false);
		EdCmd cmd;
		cmd.kind = 1;
		cmd.befores.push_back(data);
		cmd.ids.push_back(id);
		edPushCmd(std::move(cmd));
		return true;
	}

	int64_t edRemoveIds(const std::vector<int64_t>& ids) {
		const int64_t len = (int64_t)store.size();
		std::vector<int64_t> valid;
		for (int64_t id : ids) {
			if (id < 0 || id >= len) continue;
			valid.push_back(id);
		}
		if (valid.empty()) return 0;
		std::sort(valid.begin(), valid.end());
		valid.erase(std::unique(valid.begin(), valid.end()), valid.end());
		std::vector<EdRange> spans;
		size_t i = 0;
		while (i < valid.size()) {
			size_t j = i + 1;
			while (j < valid.size() && valid[j] == valid[j - 1] + 1) ++j;
			EdRange r; r.lo = valid[i]; r.hi = valid[j - 1];
			spans.push_back(r);
			i = j;
		}
		const int64_t removed = edBulkRemoveRanges(spans, true);
		if (removed > 0) {
			EdCmd cmd;
			cmd.kind = 1;
			cmd.snapshotId = edLastRemoveSnapshotId;
			edPushCmd(std::move(cmd));
		}
		return removed;
	}

	bool edDeleteSelection() {
		if (edSelection.empty()) return false;
		const int64_t removed = edBulkRemoveRanges(edSelection, true);
		if (removed <= 0) return false;
		EdCmd cmd;
		cmd.kind = 1;
		cmd.snapshotId = edLastRemoveSnapshotId;
		edPushCmd(std::move(cmd));
		return true;
	}

	// Recorded removal of the current staged selection ranges.
	int64_t edRemoveStagedRanges() {
		const std::vector<EdRange> spans = edNormalizedStage();
		edClearSelectionStage();
		if (spans.empty()) return 0;
		const int64_t removed = edBulkRemoveRanges(spans, true);
		if (removed > 0) {
			EdCmd cmd;
			cmd.kind = 1;
			cmd.snapshotId = edLastRemoveSnapshotId;
			edPushCmd(std::move(cmd));
		}
		return removed;
	}
