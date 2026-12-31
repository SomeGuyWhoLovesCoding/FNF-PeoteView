	struct ClipNote {
		double position;
		double duration;
		uint32_t index, type, lane;
		uint64_t extra = 0ull;
	};
	std::vector<ClipNote> clipboard;
	std::vector<StagedRange> stagedClipRanges;

	void stageClipboardRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedClipRanges.push_back(sr);
	}

	int64_t clipboardCopyImpl() {
		clipboard.clear();
		if (stagedClipRanges.empty()) return 0;
		std::sort(stagedClipRanges.begin(), stagedClipRanges.end(),
		    [](const StagedRange& a, const StagedRange& b) { return a.lo < b.lo; });
		std::vector<StagedRange> merged;
		for (const StagedRange& sr : stagedClipRanges) {
			if (!merged.empty() && sr.lo <= merged.back().hi + 1) {
				if (sr.hi > merged.back().hi) merged.back().hi = sr.hi;
			} else {
				merged.push_back(sr);
			}
		}
		stagedClipRanges.clear();
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		const int64_t len = (int64_t)store.size();
		double base = 0.0;
		bool haveBase = false;
		for (const StagedRange& r : merged) {
			int64_t lo = r.lo < 0 ? 0 : r.lo;
			int64_t hi = r.hi >= len ? len - 1 : r.hi;
			for (int64_t i = lo; i <= hi; ++i) {
				double p = 0.0, d = 0.0;
				uint64_t k = 0;
				if (!store.getNoteFields(i, p, d, k)) continue;
				if (!haveBase || p < base) { base = p; haveBase = true; }
				ClipNote cn;
				cn.position = p;
				cn.duration = d;
				cn.index = (uint32_t)(k >> 32);
				cn.type = (uint32_t)((k >> 8) & 0xFFFFFFu);
				cn.lane = (uint32_t)(k & 0xFFu);
				cn.extra = store.getNoteExtra(i);
				clipboard.push_back(cn);
			}
		}
		if (!haveBase) return 0;
		for (ClipNote& cn : clipboard) cn.position -= base;
		return (int64_t)clipboard.size();
	}

	int64_t clipboardCopy() { return clipboardCopyImpl(); }

	int64_t clipboardCount() const { return (int64_t)clipboard.size(); }
	bool clipboardHas() const { return !clipboard.empty(); }
	void clipboardClear() { clipboard.clear(); stagedClipRanges.clear(); }

	int64_t clipboardPaste(double anchorPos, int32_t originIndex, int32_t originLane,
	    int32_t mania, int32_t strumlineCount) {
		if (clipboard.empty()) return 0;
		if (mania < 1) mania = 1;
		if (strumlineCount < 1) strumlineCount = 1;
		const ClipNote& anchor = clipboard[0];
		auto wrapMod = [](int64_t v, int64_t m) -> int64_t {
			const int64_t r = v % m;
			return r < 0 ? r + m : r;
		};
		std::vector<StagedNote> toAdd;
		toAdd.reserve(clipboard.size());
		{
			std::shared_lock<std::shared_mutex> lk(dataMutex);
			const int64_t len = (int64_t)store.size();
			for (const ClipNote& cn : clipboard) {
				const double abs = anchorPos + cn.position;
				const uint32_t landIndex = (uint32_t)wrapMod((int64_t)originIndex + ((int64_t)cn.index - (int64_t)anchor.index), mania);
				const uint32_t landLane = (uint32_t)wrapMod((int64_t)originLane + ((int64_t)cn.lane - (int64_t)anchor.lane), strumlineCount);
				if (findNoteAtLocked(landIndex, landLane, abs, len) >= 0) continue;
				StagedNote sn;
				sn.position = abs;
				sn.duration = cn.duration;
				sn.index = landIndex;
				sn.type = cn.type;
				sn.lane = landLane;
				sn.extra = cn.extra;
				toAdd.push_back(sn);
			}
		}
		if (toAdd.empty()) return 0;
		stagedNotes = std::move(toAdd);
		return addNotes();
	}

	void edCopyBegin() {
		clearStaged();
		clipboard.clear();
	}

	bool edCopyFinish() {
		if (!edSelection.empty()) {
			for (const EdRange& r : edSelection) stageClipboardRange(r.lo, r.hi);
			clipboardCopyImpl();
		} else {
			clipboard.clear();
		}
		return clipboardHas();
	}

	bool edCopy() {
		if (edSelection.empty()) return false;
		clearStaged();
		for (const EdRange& r : edSelection) stageClipboardRange(r.lo, r.hi);
		return clipboardCopy() > 0;
	}

	bool edCut() {
		if (edSelection.empty()) return false;
		if (!edCopy()) return false;
		return edDeleteSelection();
	}

	bool edPaste(double anchorPos, int32_t originIndex, int32_t originLane, int32_t mania, int32_t strumlineCount) {
		if (clipboard.empty()) return false;
		if (clipboardPaste(anchorPos, originIndex, originLane, mania, strumlineCount) <= 0) return false;
		const std::vector<EdRange> ranges = edReadAddedRanges();
		if (ranges.empty()) return false;
		std::vector<EdNote> placed;
		for (const EdRange& r : ranges) {
			for (int64_t id = r.lo; id <= r.hi; ++id) {
				EdNote e;
				if (edReadNote(id, e)) placed.push_back(e);
			}
		}
		if (placed.empty()) return false;
		edRemapForInsertSpan(ranges);
		EdCmd cmd;
		cmd.kind = 5;
		cmd.afters = std::move(placed);
		cmd.addedRanges = ranges;
		edPushCmd(std::move(cmd));
		edSelectRanges(ranges);
		return true;
	}
