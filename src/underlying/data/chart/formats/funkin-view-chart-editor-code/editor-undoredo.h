
	struct EdCmd {
		int kind = 0;
		std::vector<EdNote> befores;
		std::vector<EdNote> afters;
		std::vector<EdRange> addedRanges;
		int32_t snapshotId = -1;
		std::vector<int64_t> ids;
		// Spam marker command: 1 add, 2 update, 3 remove, 4 chord group update.
		int markerOp = 0;
		int64_t markerId = -1;
		fvc8::SpamTrack markerBefore;
		fvc8::SpamTrack markerAfter;
		std::vector<int64_t> markerIds;
		std::vector<fvc8::SpamTrack> markerBefores;
		std::vector<fvc8::SpamTrack> markerAfters;
	};

	int edSpamIndexRaw(int64_t id) const {
		for (size_t i = 0; i < editorMarkers.size(); ++i)
			if (editorMarkers[i].id == id) return (int)i;
		return -1;
	}

	bool edSpamInsertRaw(int64_t id, const fvc8::SpamTrack& t) {
		if (!editorMode || id <= 0 || edSpamIndexRaw(id) >= 0) return false;
		if (edMarkerConflicts(t, -1)) return false;
		EditorMarker m;
		m.id = id;
		m.track = t;
		editorMarkers.push_back(m);
		edMarkerSort(editorMarkers);
		if (id >= nextEditorMarkerId) nextEditorMarkerId = id + 1;
		dirty = true;
		return true;
	}

	bool edSpamAssignRaw(int64_t id, const fvc8::SpamTrack& t) {
		const int at = edSpamIndexRaw(id);
		if (at < 0) return false;
		if (edMarkerConflicts(t, id)) return false;
		editorMarkers[(size_t)at].track = t;
		edMarkerSort(editorMarkers);
		dirty = true;
		return true;
	}

	bool edSpamAssignGroupRaw(const std::vector<int64_t>& ids,
			const std::vector<fvc8::SpamTrack>& tracks) {
		if (ids.empty() || ids.size() != tracks.size()) return false;
		std::vector<int> ats;
		ats.reserve(ids.size());
		for (size_t i = 0; i < ids.size(); ++i) {
			for (size_t j = 0; j < i; ++j)
				if (ids[j] == ids[i]) return false;
			const int at = edSpamIndexRaw(ids[i]);
			if (at < 0) return false;
			ats.push_back(at);
		}
		for (size_t i = 0; i < ids.size(); ++i)
			editorMarkers[(size_t)ats[i]].track = tracks[i];
		edMarkerSort(editorMarkers);
		dirty = true;
		return true;
	}

	bool edSpamEraseRaw(int64_t id) {
		const int at = edSpamIndexRaw(id);
		if (at < 0) return false;
		editorMarkers.erase(editorMarkers.begin() + at);
		dirty = true;
		return true;
	}

	std::vector<EdCmd> edUndoStack;
	std::vector<EdCmd> edRedoStack;

	int32_t edLastRemoveSnapshotId = -1;
	static constexpr size_t kEdUndoLimit = 256;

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
		if (cmd.markerOp != 0) {
			bool ok = false;
			{
				std::unique_lock<std::shared_mutex> lk(dataMutex);
				if (cmd.markerOp == 1) ok = edSpamEraseRaw(cmd.markerId);
				else if (cmd.markerOp == 2) ok = edSpamAssignRaw(cmd.markerId, cmd.markerBefore);
				else if (cmd.markerOp == 3) ok = edSpamInsertRaw(cmd.markerId, cmd.markerBefore);
				else if (cmd.markerOp == 4) ok = edSpamAssignGroupRaw(cmd.markerIds, cmd.markerBefores);
				else if (cmd.markerOp == 5) {
					bool allPresent = true;
					for (int64_t id : cmd.markerIds)
						if (edSpamIndexRaw(id) < 0) { allPresent = false; break; }
					if (allPresent) {
						for (int64_t id : cmd.markerIds) edSpamEraseRaw(id);
						ok = true;
					}
				}
			}
			if (!ok) {
				edUndoStack.push_back(std::move(cmd));
				return false;
			}
			edRedoStack.push_back(std::move(cmd));
			return true;
		}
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
		if (cmd.markerOp != 0) {
			bool ok = false;
			{
				std::unique_lock<std::shared_mutex> lk(dataMutex);
				if (cmd.markerOp == 1) ok = edSpamInsertRaw(cmd.markerId, cmd.markerAfter);
				else if (cmd.markerOp == 2) ok = edSpamAssignRaw(cmd.markerId, cmd.markerAfter);
				else if (cmd.markerOp == 3) ok = edSpamEraseRaw(cmd.markerId);
				else if (cmd.markerOp == 4) ok = edSpamAssignGroupRaw(cmd.markerIds, cmd.markerAfters);
				else if (cmd.markerOp == 5) {
					if (cmd.markerIds.size() == cmd.markerAfters.size()) {
						ok = true;
						size_t inserted = 0;
						for (; inserted < cmd.markerIds.size(); ++inserted) {
							if (!edSpamInsertRaw(cmd.markerIds[inserted], cmd.markerAfters[inserted])) {
								ok = false;
								break;
							}
						}
						if (!ok) {
							for (size_t j = 0; j < inserted; ++j) edSpamEraseRaw(cmd.markerIds[j]);
						}
					}
				}
			}
			if (!ok) {
				edRedoStack.push_back(std::move(cmd));
				return false;
			}
			edUndoStack.push_back(std::move(cmd));
			return true;
		}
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
