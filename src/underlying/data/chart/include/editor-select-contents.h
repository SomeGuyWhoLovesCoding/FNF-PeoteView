// Part of the chart extern (class ChartFileReader in chart_file_core.cpp).
// Included inside the class body; do not include this file directly.
//
// editor-select-contents.h — the editor's selection of chart contents: the
// inclusive id ranges, staging, normalization and id remapping.

	struct EdRange { int64_t lo = 0; int64_t hi = 0; };

	std::vector<EdRange> edSelection;

	std::vector<EdRange> edStageRanges;

	static int edLowerBoundRange(const std::vector<EdRange>& arr, int64_t v) {
		size_t lo = 0, hi = arr.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (arr[mid].lo <= v) lo = mid + 1; else hi = mid;
		}
		return (int)lo;
	}

	int64_t edSelectionSize() const {
		int64_t n = 0;
		for (const EdRange& r : edSelection) n += r.hi - r.lo + 1;
		return n;
	}
	bool edIsSelected(int64_t id) const {
		const int i = edLowerBoundRange(edSelection, id);
		return i > 0 && edSelection[(size_t)(i - 1)].hi >= id;
	}
	bool edHasSelection() const { return !edSelection.empty(); }

	// In-place coalesce: drops empty spans and merges touching/overlapping
	// ones while keeping the vector's capacity (no allocation per remap).
	void edCoalesce() {
		size_t w = 0;
		for (size_t r = 0; r < edSelection.size(); ++r) {
			const EdRange cur = edSelection[r];
			if (cur.lo > cur.hi) continue;
			if (w > 0 && edSelection[w - 1].hi + 1 >= cur.lo) {
				if (cur.hi > edSelection[w - 1].hi) edSelection[w - 1].hi = cur.hi;
			} else {
				if (w != r) edSelection[w] = cur;
				++w;
			}
		}
		edSelection.resize(w);
	}

	void edInsertId(int64_t id) {
		const int i = edLowerBoundRange(edSelection, id);
		const bool mergedBefore = i > 0 && edSelection[(size_t)(i - 1)].hi + 1 >= id;
		const bool mergedAfter = i < (int)edSelection.size() && edSelection[(size_t)i].lo <= id + 1;
		if (mergedBefore && mergedAfter) {
			edSelection[(size_t)(i - 1)].hi = edSelection[(size_t)i].hi;
			edSelection.erase(edSelection.begin() + (i));
		} else if (mergedBefore) {
			edSelection[(size_t)(i - 1)].hi = id;
		} else if (mergedAfter) {
			edSelection[(size_t)i].lo = id;
		} else {
			EdRange r; r.lo = id; r.hi = id;
			edSelection.insert(edSelection.begin() + i, r);
		}
	}

	bool edToggleSelected(int64_t id) {
		if (id < 0 || id >= (int64_t)store.size()) return false;
		const int i = edLowerBoundRange(edSelection, id);
		if (i > 0 && edSelection[(size_t)(i - 1)].hi >= id) {
			EdRange& r = edSelection[(size_t)(i - 1)];
			if (r.lo == id && r.hi == id) {
				edSelection.erase(edSelection.begin() + (i - 1));
			} else if (r.lo == id) {
				r.lo = id + 1;
			} else if (r.hi == id) {
				r.hi = id - 1;
			} else {
				// Split into [lo..id-1] and [id+1..hi]. The insert may reallocate,
				// so re-index the vector after it instead of using the reference.
				const int64_t oldHi = r.hi;
				edSelection[(size_t)(i - 1)].hi = id - 1;
				EdRange tail; tail.lo = id + 1; tail.hi = oldHi;
				edSelection.insert(edSelection.begin() + i, tail);
			}
			return false;
		}
		edInsertId(id);
		return true;
	}

	void edClearSelection() { edSelection.clear(); }

	void edSelectAll() {
		const int64_t len = (int64_t)store.size();
		if (len <= 0) { edSelection.clear(); return; }
		edSelection.clear();
		EdRange r; r.lo = 0; r.hi = len - 1;
		edSelection.push_back(r);
	}

	void edStageSelectionRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		EdRange r; r.lo = lo; r.hi = hi;
		edStageRanges.push_back(r);
	}

	void edClearSelectionStage() { edStageRanges.clear(); }

	// Normalizes staged ranges: sorted, merged-touching, clamped to the store.
	std::vector<EdRange> edNormalizedStage() const {
		std::vector<EdRange> in = edStageRanges;
		std::sort(in.begin(), in.end(), [](const EdRange& a, const EdRange& b) {
			if (a.lo != b.lo) return a.lo < b.lo;
			return a.hi < b.hi;
		});
		const int64_t len = (int64_t)store.size();
		std::vector<EdRange> out;
		for (const EdRange& s : in) {
			int64_t lo = s.lo < 0 ? 0 : s.lo;
			int64_t hi = s.hi >= len ? len - 1 : s.hi;
			if (lo > hi) continue;
			if (!out.empty() && out.back().hi + 1 >= lo) {
				if (hi > out.back().hi) out.back().hi = hi;
			} else {
				EdRange r; r.lo = lo; r.hi = hi;
				out.push_back(r);
			}
		}
		return out;
	}

	// Replaces the selection with exactly the staged ranges (clamped/merged).
	void edSelectStaged() {
		edSelection = edNormalizedStage();
		edStageRanges.clear();
	}

	// Adds the staged ranges to the selection (union of normalized spans).
	void edAddStagedToSelection() {
		std::vector<EdRange> incoming = edNormalizedStage();
		edStageRanges.clear();
		if (incoming.empty()) return;
		std::sort(edSelection.begin(), edSelection.end(), [](const EdRange& a, const EdRange& b) { return a.lo < b.lo; });
		std::vector<EdRange> uni;
		size_t a = 0, b = 0;
		while (a < edSelection.size() || b < incoming.size()) {
			EdRange r;
			if (b >= incoming.size() || (a < edSelection.size() && edSelection[a].lo <= incoming[b].lo)) {
				r = edSelection[a++];
			} else {
				r = incoming[b++];
			}
			if (!uni.empty() && uni.back().hi + 1 >= r.lo) {
				if (r.hi > uni.back().hi) uni.back().hi = r.hi;
			} else {
				uni.push_back(r);
			}
		}
		edSelection = std::move(uni);
	}

	void edSelectRanges(const std::vector<EdRange>& ranges) {
		const int64_t len = (int64_t)store.size();
		std::vector<EdRange> out;
		for (const EdRange& r : ranges) {
			int64_t lo = r.lo < 0 ? 0 : r.lo;
			int64_t hi = r.hi >= len ? len - 1 : r.hi;
			if (lo > hi) continue;
			if (!out.empty() && out.back().hi + 1 >= lo) {
				if (hi > out.back().hi) out.back().hi = hi;
			} else {
				EdRange n; n.lo = lo; n.hi = hi;
				out.push_back(n);
			}
		}
		edSelection = std::move(out);
	}

	int32_t edSelectionRangeCount() const { return (int32_t)edSelection.size(); }
	int64_t edSelectionRangeLo(int32_t at) const {
		if (at < 0 || at >= (int32_t)edSelection.size()) return -1;
		return edSelection[(size_t)at].lo;
	}
	int64_t edSelectionRangeHi(int32_t at) const {
		if (at < 0 || at >= (int32_t)edSelection.size()) return -1;
		return edSelection[(size_t)at].hi;
	}

	// Selection remap for an insert: every selected endpoint at or after the
	// insert point moves up. (lo <= hi, so both endpoints test the same way.)
	void edRemapForInsert(int64_t at) {
		if (edSelection.empty()) return;
		for (EdRange& r : edSelection) {
			if (r.lo >= at) r.lo += 1;
			if (r.hi >= at) r.hi += 1;
		}
		edCoalesce();
	}

	void edRemapForInsertSpan(const std::vector<EdRange>& ranges) {
		if (edSelection.empty() || ranges.empty()) return;
		std::vector<EdRange> sorted = ranges;
		std::sort(sorted.begin(), sorted.end(), [](const EdRange& a, const EdRange& b) {
			if (a.lo != b.lo) return a.lo < b.lo;
			return a.hi < b.hi;
		});
		for (const EdRange& r : sorted) {
			const int64_t at = r.lo;
			const int64_t count = r.hi - r.lo + 1;
			for (EdRange& s : edSelection) {
				if (s.lo >= at) s.lo += count;
				if (s.hi >= at) s.hi += count;
			}
		}
		edCoalesce();
	}

	void edRemapForRemove(int64_t at) {
		if (edSelection.empty()) return;
		for (EdRange& r : edSelection) {
			if (r.hi < at) continue;
			if (r.lo > at) r.lo -= 1;
			r.hi -= 1;
		}
		edCoalesce();
	}

	// Selection remap for removing [lo..hi]: ids below stay, ids above shift
	// down by count, and a selected range that straddles the removed span
	// keeps BOTH surviving sides as one range [.. lo-1] + [lo .. hi-count]
	// = [lo' .. hi-count]. A range wholly inside the removed span disappears.
	void edRemapForRemoveSpan(int64_t lo, int64_t hi) {
		if (edSelection.empty() || lo > hi) return;
		const int64_t count = hi - lo + 1;
		for (EdRange& r : edSelection) {
			if (r.hi < lo) continue;
			if (r.lo > hi) { r.lo -= count; r.hi -= count; continue; }
			if (r.lo >= lo && r.hi <= hi) { r.lo = 1; r.hi = 0; continue; }
			if (r.lo >= lo) r.lo = lo;
			r.hi = r.hi > hi ? r.hi - count : lo - 1;
		}
		edCoalesce();
	}
