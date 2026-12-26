// Part of the chart extern (class ChartFileReader in chart_file_core.cpp).
// Included inside the class body; do not include this file directly.
//
// editor-undoredo.h — the editor's undo/redo history stacks and replay of
// every recorded chart-contents command.

	struct EdCmd {
		int kind = 0; // 0 add, 1 remove, 2 replace, 3 mirror, 4 shift, 5 paste
		std::vector<EdNote> befores;
		std::vector<EdNote> afters;
		std::vector<EdRange> addedRanges;
		int32_t snapshotId = -1;
		std::vector<int64_t> ids;
	};

	std::vector<EdCmd> edUndoStack;
	std::vector<EdCmd> edRedoStack;

	int32_t edLastRemoveSnapshotId = -1;
	static constexpr size_t kEdUndoLimit = 256;

	// ---- history ----
	void edDropCmd(EdCmd& cmd) {
		if (cmd.snapshotId >= 0) {
			dropRemovalSnapshot(cmd.snapshotId);
			cmd.snapshotId = -1;
		}
	}

	void edClearRedo() {
		for (EdCmd& cmd : edRedoStack) edDropCmd(cmd);
		edRedoStack.clear();
	}

	void edPushCmd(EdCmd&& cmd) {
		edUndoStack.push_back(std::move(cmd));
		if (edUndoStack.size() > kEdUndoLimit) {
			EdCmd dropped = std::move(edUndoStack.front());
			edUndoStack.erase(edUndoStack.begin());
			edDropCmd(dropped);
		}
		edClearRedo();
	}

	bool edCanUndo() const { return !edUndoStack.empty(); }
	bool edCanRedo() const { return !edRedoStack.empty(); }

	bool edUndo() {
		if (edUndoStack.empty()) return false;
		EdCmd cmd = std::move(edUndoStack.back());
		edUndoStack.pop_back();
		switch (cmd.kind) {
			case 0: {
				if (cmd.addedRanges.empty() || edBulkRemoveRanges(cmd.addedRanges, false) <= 0) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.addedRanges.clear();
				break;
			}
			case 1: {
				std::vector<EdRange> ranges;
				if (cmd.snapshotId >= 0) {
					if (replayRemovalSnapshot(cmd.snapshotId) <= 0) {
						edUndoStack.push_back(std::move(cmd));
						return false;
					}
					ranges = edReadAddedRanges();
				} else if (!cmd.ids.empty()) {
					const int64_t backId = edSilentInsertAt(cmd.ids[0], cmd.befores[0]);
					if (backId < 0) {
						edUndoStack.push_back(std::move(cmd));
						return false;
					}
					EdRange r; r.lo = backId; r.hi = backId;
					ranges.push_back(r);
				} else {
					ranges = edBulkAdd(cmd.befores);
					if (ranges.empty()) {
						edUndoStack.push_back(std::move(cmd));
						return false;
					}
				}
				cmd.addedRanges = ranges;
				edRemapForInsertSpan(ranges);
				edSelectRanges(ranges);
				break;
			}
			case 2: {
				if (cmd.ids.size() < 2 || cmd.befores.empty() || cmd.afters.empty()) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				const int64_t curId = cmd.ids[1];
				if (!edNoteMatches(curId, cmd.afters[0])) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				// Replace in place through the position-sorted store, so a
				// position-changing replace undoes back to its sorted slot.
				const int64_t prevId = edSilentReplace(curId, cmd.befores[0]);
				if (prevId < 0) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.ids[0] = prevId;
				break;
			}
			case 3: {
				if (cmd.addedRanges.empty() || cmd.befores.empty()) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				const EdNote& axis = cmd.befores[0];
				if (edMirrorCommit(cmd.addedRanges, (uint32_t)axis.idx, (uint32_t)axis.lane) <= 0) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				break;
			}
			case 4: {
				if (cmd.addedRanges.empty() || cmd.befores.empty()) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				const EdNote& d = cmd.befores[0];
				const uint32_t m = (uint32_t)d.type == 0u ? 1u : (uint32_t)d.type;
				const uint32_t s = (uint32_t)d.lane == 0u ? 1u : (uint32_t)d.lane;
				const uint32_t di = (uint32_t)d.dur % m;
				const uint32_t dl = (uint32_t)d.idx % s;
				const uint32_t invIndex = di == 0u ? 0u : m - di;
				const uint32_t invLane = dl == 0u ? 0u : s - dl;
				if (edShiftCommit(cmd.addedRanges, (int32_t)invIndex, (int32_t)invLane,
						(int32_t)m, (int32_t)s) <= 0) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				break;
			}
			case 5: {
				if (cmd.addedRanges.empty() || edBulkRemoveRanges(cmd.addedRanges, false) <= 0) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.addedRanges.clear();
				break;
			}
			default: {
				edUndoStack.push_back(std::move(cmd));
				return false;
			}
		}
		edRedoStack.push_back(std::move(cmd));
		return true;
	}

	bool edRedo() {
		if (edRedoStack.empty()) return false;
		EdCmd cmd = std::move(edRedoStack.back());
		edRedoStack.pop_back();
		switch (cmd.kind) {
			case 0: {
				const int64_t id0 = !cmd.ids.empty()
					? edSilentInsertAt(cmd.ids[0], cmd.afters[0])
					: edSilentAdd(cmd.afters[0]);
				if (id0 < 0) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				EdRange r; r.lo = id0; r.hi = id0;
				std::vector<EdRange> ranges0; ranges0.push_back(r);
				cmd.addedRanges = ranges0;
				edSelectRanges(ranges0);
				break;
			}
			case 1: {
				if (cmd.addedRanges.empty() || edBulkRemoveRanges(cmd.addedRanges, false) <= 0) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.addedRanges.clear();
				break;
			}
			case 2: {
				if (cmd.ids.size() < 2 || cmd.befores.empty() || cmd.afters.empty()) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				const int64_t curId = cmd.ids[0];
				if (!edNoteMatches(curId, cmd.befores[0])) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				const int64_t nextId = edSilentReplace(curId, cmd.afters[0]);
				if (nextId < 0) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.ids[1] = nextId;
				break;
			}
			case 3: {
				if (cmd.addedRanges.empty() || cmd.befores.empty()) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				const EdNote& axis = cmd.befores[0];
				if (edMirrorCommit(cmd.addedRanges, (uint32_t)axis.idx, (uint32_t)axis.lane) <= 0) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				break;
			}
			case 4: {
				if (cmd.addedRanges.empty() || cmd.befores.empty()) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				const EdNote& d = cmd.befores[0];
				const uint32_t m = (uint32_t)d.type == 0u ? 1u : (uint32_t)d.type;
				const uint32_t s = (uint32_t)d.lane == 0u ? 1u : (uint32_t)d.lane;
				const uint32_t di = (uint32_t)d.dur % m;
				const uint32_t dl = (uint32_t)d.idx % s;
				if (edShiftCommit(cmd.addedRanges, (int32_t)di, (int32_t)dl,
						(int32_t)m, (int32_t)s) <= 0) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				break;
			}
			case 5: {
				// Re-insert the notes recorded at paste time: self-contained,
				// independent of the live clipboard and its occupied-slot scan.
				if (cmd.afters.empty()) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				const std::vector<EdRange> ranges5 = edBulkAdd(cmd.afters);
				if (ranges5.empty()) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.addedRanges = ranges5;
				edRemapForInsertSpan(ranges5);
				edSelectRanges(ranges5);
				break;
			}
			default: {
				edRedoStack.push_back(std::move(cmd));
				return false;
			}
		}
		edUndoStack.push_back(std::move(cmd));
		return true;
	}
